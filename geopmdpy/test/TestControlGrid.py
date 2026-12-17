#!/usr/bin/env python3
#  Copyright (c) 2015 - 2026 Intel Corporation
#  SPDX-License-Identifier: BSD-3-Clause
#
from geopmdpy import grid
from unittest import TestCase, main, mock
import json
import re
import tempfile
import os


class TestControlGrid(TestCase):
    def setUp(self):
        # Mock the dependencies to avoid requiring actual geopm installation
        self.topo_patcher = mock.patch('geopmdpy.grid.topo')
        self.pio_patcher = mock.patch('geopmdpy.grid.pio')

        self.mock_topo = self.topo_patcher.start()
        self.mock_pio = self.pio_patcher.start()

        # Set up default mock return values
        self.mock_topo.num_domain.return_value = 2
        self.mock_topo.domain_name.return_value = 'package'
        self.mock_topo.domain_nested.side_effect = lambda inner, outer, outer_idx: [outer_idx]
        self.mock_topo.DOMAIN_BOARD = 0
        # Set up pio.read_signal to return consistent values for min, max, step
        self.mock_pio.read_signal.side_effect = lambda signal, domain, idx: float({
            'CPU_FREQUENCY_MIN_AVAIL': 1000000,
            'CPU_FREQUENCY_MAX_AVAIL': 3000000,
            'CPU_FREQUENCY_STICKER': 2000000,
            'CPU_FREQUENCY_STEP': 100000,
            'CPU_POWER_MIN_AVAIL': 100,
            'CPU_POWER_LIMIT_DEFAULT': 200,
            'CPU_UNCORE_FREQUENCY_MAX_CONTROL': 2000000,  # Add this for cpu_uncore_frequency
            'UNCORE::INITIAL_MIN_FREQ_KHZ': 1000000,
            'UNCORE::INITIAL_MAX_FREQ_KHZ': 2000000,
        }.get(signal, 1000.0))
        self.mock_pio.control_domain_type.return_value = 'package'
        self.mock_pio.signal_names.return_value = []
        self.mock_pio.push_control.return_value = 'mock_handle'
        self.mock_pio.adjust.return_value = None
        self.mock_pio.write_batch.return_value = None

        # Create test instances
        self.grid = grid.ControlGrid(['--sweep', 'cpu-freq@package'])
        self.empty_grid = grid.ControlGrid([])

    def tearDown(self):
        self.topo_patcher.stop()
        self.pio_patcher.stop()

    def test_init_default_argv(self):
        """Test initialization with default argv"""
        # Test that argv defaults correctly
        with mock.patch('sys.argv', ['script.py', '--sweep', 'cpu-freq@package']):
            test_grid = grid.ControlGrid()
            self.assertEqual(len(test_grid.control_name), 2)

    def test_init_with_cpu_frequency(self):
        """Test initialization with CPU frequency argument"""
        self.assertEqual(len(self.grid.control_name), 2)  # num_domain returns 2
        self.assertEqual(self.grid.control_name[0], 'cpu_frequency')
        self.assertEqual(self.grid.domain_type[0], 'package')
        self.assertEqual(self.grid.domain_idx[0], 0)

    def test_init_with_coordinate(self):
        """Test initialization with coordinate argument"""
        test_grid = grid.ControlGrid(['--sweep', 'cpu-freq@package', '--coordinate', '1', '2'])
        self.assertEqual(test_grid.coordinate, [1, 2])

    def test_init_with_coordinate_file(self):
        """Test initialization with coordinate file"""
        with tempfile.NamedTemporaryFile(mode='w', delete=False) as f:
            f.write('1 2 3')
            temp_filename = f.name

        try:
            test_grid = grid.ControlGrid(['--sweep', 'cpu-freq@package', '--coordinate-file', temp_filename])
            self.assertEqual(test_grid.coordinate, [1, 2, 3])
        finally:
            os.unlink(temp_filename)

    def test_init_with_coordinate_range(self):
        """Test initialization with coordinate range flag"""
        test_grid = grid.ControlGrid(['--sweep', 'cpu-freq@package', '--coordinate-range'])
        self.assertTrue(test_grid.coordinate_range)

    def test_init_with_write_flag(self):
        """Test initialization with write flag"""
        test_grid = grid.ControlGrid(['--sweep', 'cpu-freq@package', '--coordinate', '1', '2', '--write'])
        self.assertTrue(test_grid.do_write)
        self.assertEqual(test_grid.coordinate, [1, 2])

    def test_init_with_write_flag_no_coordinate(self):
        """Test initialization with write flag but no coordinate raises error"""
        with self.assertRaises(ValueError) as context:
            grid.ControlGrid(['--sweep', 'cpu-freq@package', '--write'])
        self.assertIn('Either --coordinate or --coordinate-file must also be provided', str(context.exception))

    def test_add_dimension(self):
        """Test adding dimensions to the grid"""
        idx = self.empty_grid.add_dimension('cpu_frequency', 'board')
        self.assertEqual(idx, 1)  # Returns len(control_name) - 1, which is 2-1=1 for 2 domains
        idx = self.grid.add_dimension('cpu_frequency', 'package')
        self.assertEqual(idx, 3)  # Grid starts with 2, adds 2 more, so len-1 = 4-1=3
        self.assertIn('cpu_frequency', self.grid.control_name)
        self.assertIn('package', self.grid.domain_type)

    def test_add_dimension_invalid_control(self):
        """Test adding invalid control raises error"""
        # The method checks if control_name is in _CLI_FLAG_TO_CONTROL first,
        # which raises a KeyError, then converts to ValueError
        with self.assertRaises(KeyError):
            self.empty_grid.add_dimension('invalid_control', 'package')

    def test_add_dimension_invalid_domain_nesting(self):
        """Test adding dimension with invalid domain nesting"""
        self.mock_topo.domain_nested.side_effect = RuntimeError("Domain nesting error")
        with self.assertRaises(ValueError) as context:
            self.empty_grid.add_dimension('cpu_frequency', 'package')
        self.assertIn('Control cpu_frequency cannot be applied to domain package', str(context.exception))

    def test_get_minimum(self):
        """Test getting minimum value for a control"""
        min_freq = self.grid.get_minimum('cpu_frequency', 'board')
        self.assertIsInstance(min_freq, float)

    def test_get_maximum(self):
        """Test getting maximum value for a control"""
        max_freq = self.grid.get_maximum('cpu_frequency', 'board')
        self.assertIsInstance(max_freq, float)

    def test_get_step(self):
        """Test getting step value for a control"""
        step_freq = self.grid.get_step('cpu_frequency')
        self.assertIsInstance(step_freq, float)

    def test_get_range_with_numeric_value(self):
        """Test _get_range with numeric values like power controls"""
        # Test with cpu_power which has a numeric step value
        step = self.grid._get_range('cpu_power', 'board', 3)
        self.assertEqual(step, 1)

    def test_get_range_invalid_control(self):
        """Test _get_range with invalid control name"""
        with self.assertRaises(ValueError) as context:
            self.grid._get_range('invalid_control', 'board', 1)
        self.assertIn("Control invalid_control is not recognized", str(context.exception))

    def test_get_dimensions(self):
        """Test getting dimensions iterator"""
        dimensions = list(self.grid.get_dimensions())
        self.assertEqual(len(dimensions), 2)
        self.assertEqual(dimensions[0], ('cpu_frequency', 'package', 0))
        self.assertEqual(dimensions[1], ('cpu_frequency', 'package', 1))

    def test_get_dimension_grid(self):
        """Test getting grid values for a dimension"""
        grid_values = self.grid.get_dimension_grid(0)
        self.assertIsInstance(grid_values, list)
        self.assertEqual(len(grid_values), 11)  # (2000000-1000000)/100000 + 1
        self.assertEqual(grid_values[0], 1000000.0)
        self.assertEqual(grid_values[-1], 2000000.0)

    def test_get_dimension_grid_uneven_division(self):
        """Test error handling for uneven grid division"""
        # Both ends are on the hardware step grid, but 1000000 to 2000000 is
        # not a whole number of 300000 steps
        with self.assertRaises(ValueError) as context:
            grid.ControlGrid(['--sweep', 'cpu-freq@package=1000000:2000000:300000'])
        self.assertIn("max - min (1 MHz) is not evenly divisible by step size 300 kHz",
                      str(context.exception))

    def test_get_dimension_grid_no_steps(self):
        """Test error handling for grid with no steps"""
        # Mock values where max < min
        self.mock_pio.read_signal.side_effect = lambda signal, domain, idx: float({
            'CPU_FREQUENCY_MIN_AVAIL': 2000000,
            'CPU_FREQUENCY_STICKER': 1000000,  # Max < min
            'CPU_FREQUENCY_STEP': 100000,
        }.get(signal, 1000.0))

        with self.assertRaises(ValueError) as context:
            self.grid.get_dimension_grid(0)
        self.assertIn("Grid for cpu_frequency has maximum less than minimum", str(context.exception))

    def test_get_grid_data(self):
        """Test getting grid data structure"""
        grid_data = self.grid.get_grid_data()
        self.assertEqual(len(grid_data), 2)
        self.assertIn('control', grid_data[0])
        self.assertIn('domain', grid_data[0])
        self.assertIn('domain_idx', grid_data[0])
        self.assertIn('settings', grid_data[0])

    def test_get_json(self):
        """Test JSON output generation"""
        json_output = self.grid.get_json()
        self.assertIsInstance(json_output, str)
        # Verify it's valid JSON
        parsed = json.loads(json_output)
        self.assertIsInstance(parsed, list)

    def test_run_coordinate_range(self):
        """Test run method with coordinate range flag"""
        self.grid.coordinate_range = True

        output = self.grid.run()
        # Should return space-separated dimension sizes
        self.assertEqual(output, '11 11')  # Both dimensions have 11 settings

    def test_run_without_coordinate(self):
        """Test run method without coordinate (returns JSON)"""
        output = self.grid.run()
        # Should return JSON when no coordinate is set
        parsed = json.loads(output)
        self.assertIsInstance(parsed, list)

    def test_run_with_coordinate(self):
        """Test run method with coordinate (returns config string)"""
        self.grid.coordinate = [0, 1]

        output = self.grid.run()
        # Should return config string when coordinate is set
        self.assertIsInstance(output, str)
        self.assertNotIn('[', output)  # Should not be JSON

    def test_run_with_write_flag(self):
        """Test run method with write flag"""
        self.grid.coordinate = [0, 1]
        self.grid.do_write = True

        output = self.grid.run()
        # Should return empty string when writing
        self.assertEqual(output, "")
        # Verify pio methods were called
        self.mock_pio.push_control.assert_called()
        self.mock_pio.adjust.assert_called()
        self.mock_pio.write_batch.assert_called_once()

    def test_get_config(self):
        """Test getting configuration for specific coordinate"""
        config = self.grid.get_config([0, 1])
        # 2 dimensions plus the forced performance-governor entry
        self.assertEqual(len(config), 3)
        # Each config item should be a tuple with (control, domain, domain_idx, value)
        self.assertEqual(len(config[0]), 4)
        self.assertEqual(config[0], ('CPU_FREQUENCY_GOVERNOR_CONTROL', 'board', 0, 0))

    def test_get_config_no_grid(self):
        """Test error when getting config with no grid configured"""
        with self.assertRaises(RuntimeError) as context:
            self.empty_grid.get_config([])
        self.assertIn("ControlGrid has not been configured", str(context.exception))

    def test_get_config_wrong_coordinate_size(self):
        """Test error when coordinate size doesn't match grid dimensions"""
        with self.assertRaises(ValueError) as context:
            self.grid.get_config([1])  # Grid has 2 dimensions, providing only 1
        self.assertIn("Input coordinate not correctly sized", str(context.exception))

    def test_get_config_str(self):
        """Test getting configuration as string"""
        config_str = self.grid.get_config_str([0, 1])
        self.assertIsInstance(config_str, str)
        self.assertIn('\n', config_str)  # Should have newlines between commands

    def test_write_config(self):
        """Test write_config method with proper pio mocking"""
        self.grid.write_config([0, 1])

        # Verify pio methods were called correctly: 2 dimensions plus the
        # forced performance-governor entry
        self.assertEqual(self.mock_pio.push_control.call_count, 3)
        self.assertEqual(self.mock_pio.adjust.call_count, 3)
        self.mock_pio.write_batch.assert_called_once()

    def test_cli_flag_to_control_mappings(self):
        """Test that all control mappings are properly defined"""
        expected_controls = [
            'cpu_frequency', 'cpu_uncore_frequency', 'cpu_power',
            'gpu_frequency', 'gpu_power'
        ]

        for control in expected_controls:
            self.assertIn(control, grid._CLI_FLAG_TO_CONTROL)
            mapping = grid._CLI_FLAG_TO_CONTROL[control]
            self.assertEqual(len(mapping), 4)  # Should have control, min, max, step

    def test_multiple_control_types(self):
        """Test adding multiple different control types"""
        # Now all control types should be processed
        test_grid = grid.ControlGrid([
            '--sweep', 'cpu-freq@package',
            '--sweep', 'cpu-power@board'
        ])

        # Should have added dimensions for both control types
        # cpu_frequency: 2 domains, cpu_power: 2 domains = 4 total
        self.assertEqual(len(test_grid.control_name), 4)
        self.assertIn('cpu_frequency', test_grid.control_name)
        self.assertIn('cpu_power', test_grid.control_name)

    def test_coordinate_vs_coordinate_file_mutual_exclusion(self):
        """Test that coordinate and coordinate-file are mutually exclusive"""
        # This should work without error since argparse handles mutual exclusion
        with self.assertRaises(SystemExit):
            grid.ControlGrid([
                '--sweep', 'cpu-freq@package',
                '--coordinate', '1', '2',
                '--coordinate-file', 'nonexistent.txt'
            ])

    def test_main_function_success(self):
        """Test main function with successful execution"""
        with mock.patch('sys.argv', ['grid.py', '--sweep', 'cpu-freq@package']):
            with mock.patch('builtins.print') as mock_print:
                with mock.patch('geopmdpy.grid.topo') as mock_topo:
                    with mock.patch('geopmdpy.grid.pio') as mock_pio:
                        mock_topo.num_domain.return_value = 2
                        mock_topo.domain_name.return_value = 'package'
                        mock_topo.domain_nested.return_value = None
                        mock_topo.DOMAIN_BOARD = 0
                        mock_pio.read_signal.side_effect = lambda signal, domain, idx: float({
                            'CPU_FREQUENCY_MIN_AVAIL': 1000000,
                            'CPU_FREQUENCY_MAX_AVAIL': 3000000,
                            'CPU_FREQUENCY_STICKER': 2000000,
                            'CPU_FREQUENCY_STEP': 100000,
                        }.get(signal, 1000.0))
                        mock_pio.control_domain_type.return_value = 'package'
                        mock_pio.signal_names.return_value = []
                        result = grid.main()
                        self.assertEqual(result, 0)
                        mock_print.assert_called_once()

    def test_main_function_error_handling(self):
        """Test main function error handling"""
        with mock.patch('sys.argv', ['grid.py', '--invalid-arg']):
            # ArgumentParser raises SystemExit(2) on invalid arguments
            # This is not caught by the Exception handler in main()
            with self.assertRaises(SystemExit) as context:
                grid.main()
            self.assertEqual(context.exception.code, 2)

    def test_main_function_with_debug(self):
        """Test main function with debug environment variable"""
        with mock.patch('sys.argv', ['grid.py', '--invalid-arg']):
            with mock.patch.dict('os.environ', {'GEOPM_DEBUG': '1'}):
                with self.assertRaises(SystemExit):
                    grid.main()

    def test_main_function_exception_handling(self):
        """Test main function handling of actual exceptions (not SystemExit)"""
        with mock.patch('sys.argv', ['grid.py', '--sweep', 'cpu-freq@package']):
            with mock.patch('builtins.print') as mock_print:
                with mock.patch('geopmdpy.grid.ControlGrid') as mock_grid_class:
                    # Mock ControlGrid to raise an exception
                    mock_grid_class.side_effect = RuntimeError("Test error")
                    result = grid.main()
                    self.assertEqual(result, 1)
                    mock_print.assert_called_once_with("Error: Test error")

    def test_gpu_power_tuple_resolution(self):
        """Test GPU power tuple-based range resolution"""
        mapping = grid._CLI_FLAG_TO_CONTROL['gpu_power']
        self.assertIsInstance(mapping[1], tuple)
        self.assertIsInstance(mapping[2], tuple)

        # Simulate failure for the first tuple entry and ensure fallback is used
        def fake_read(signal, domain, idx):
            if signal.startswith("LEVELZERO::"):
                raise RuntimeError("signal unavailable")
            return 123.0 if signal == "GPU_POWER_LIMIT_CONTROL" else 456.0

        self.mock_pio.read_signal.side_effect = fake_read
        minimum = self.grid.get_minimum('gpu_power', 'board')
        maximum = self.grid.get_maximum('gpu_power', 'board')

        self.assertEqual(minimum, 200)  # Falls back to default numeric value
        self.assertEqual(maximum, 123.0)  # Falls back to alternate signal

    def test_all_argument_types_defined(self):
        """Test that all control arguments are properly defined and processed"""
        # Test that the parser accepts all defined arguments and processes them
        # Use a simpler test that doesn't trigger the uneven division error
        test_grid = grid.ControlGrid([
            '--sweep', 'cpu-freq@package',
            '--sweep', 'cpu-power@board'
        ])

        # All control types should be processed now
        # cpu_frequency: 2 domains, cpu_power: 2 domains = 4 total
        self.assertEqual(len(test_grid.control_name), 4)
        self.assertIn('cpu_frequency', test_grid.control_name)
        self.assertIn('cpu_power', test_grid.control_name)

    def test_create_parser(self):
        """Test parser creation and argument definitions"""
        parser = self.grid._create_parser()
        self.assertIsNotNone(parser)

        # Test that expected arguments are present
        action_dests = [action.dest for action in parser._actions]
        self.assertIn('sweep', action_dests)
        self.assertIn('list_controls', action_dests)
        self.assertIn('coordinate', action_dests)
        self.assertIn('coordinate_file', action_dests)
        self.assertIn('coordinate_range', action_dests)
        self.assertIn('write', action_dests)

    def test_get_config_with_default_coordinate(self):
        """Test get_config using instance's default coordinate"""
        self.grid.coordinate = [0, 1]

        config = self.grid.get_config()  # No coordinate argument
        # 2 dimensions plus the forced performance-governor entry
        self.assertEqual(len(config), 3)

    def test_native_domain_resolves_domain(self):
        """native_domain maps the control signal to its native domain name"""
        self.mock_pio.control_domain_type.return_value = 7
        self.mock_topo.domain_name.return_value = 'core'
        result = grid.native_domain('cpu_frequency')
        self.mock_pio.control_domain_type.assert_called_with('CPU_FREQUENCY_MAX_CONTROL')
        self.mock_topo.domain_name.assert_called_with(7)
        self.assertEqual(result, 'core')

    def test_native_domain_prefetch_uses_first_sequence(self):
        """native_domain uses the first prefetch MSR for the prefetch control"""
        grid.native_domain('prefetch_disable')
        self.mock_pio.control_domain_type.assert_called_with(
            grid._PREFETCHER_CONTROL_SEQUENCE[0])

    def test_list_controls_str_lists_all_controls(self):
        """list_controls_str renders a header plus one row per control"""
        output = self.grid.list_controls_str()
        self.assertIn('CONTROL', output)
        self.assertIn('DOMAIN', output)
        self.assertIn('UNITS', output)
        for alias in grid._PREFERRED_ALIAS.values():
            self.assertIn(alias, output)
        # One header line plus one line per control
        self.assertEqual(len(output.splitlines()),
                         1 + len(grid._CLI_FLAG_TO_CONTROL))

    def test_list_controls_str_marks_unavailable(self):
        """A control whose range cannot be read is shown as 'n/a'"""
        self.mock_pio.read_signal.side_effect = RuntimeError("unavailable")
        output = self.grid.list_controls_str()
        self.assertIn('n/a', output)
        # The listing still contains every control
        self.assertEqual(len(output.splitlines()),
                         1 + len(grid._CLI_FLAG_TO_CONTROL))

    def test_sweep_override_flows_to_range(self):
        """A --sweep triple populates range_overrides and get_minimum/max/step"""
        test_grid = grid.ControlGrid(
            ['--sweep', 'cpu-freq@package=1200000:1800000:100000'])
        self.assertEqual(
            test_grid.range_overrides['cpu_frequency'],
            {'min': 1200000.0, 'max': 1800000.0, 'step': 100000.0})
        self.assertEqual(test_grid.get_minimum('cpu_frequency', 'package'), 1200000.0)
        self.assertEqual(test_grid.get_maximum('cpu_frequency', 'package'), 1800000.0)
        self.assertEqual(test_grid.get_step('cpu_frequency'), 100000.0)

    def test_sweep_partial_override(self):
        """An omitted field falls back to the auto-detected value"""
        test_grid = grid.ControlGrid(['--sweep', 'cpu-freq@package=::100000'])
        self.assertEqual(test_grid.range_overrides['cpu_frequency'], {'step': 100000.0})
        # min/max still come from the mocked signals
        self.assertEqual(test_grid.get_minimum('cpu_frequency', 'package'), 1000000.0)
        self.assertEqual(test_grid.get_step('cpu_frequency'), 100000.0)

    def test_sweep_auto_domain(self):
        """Omitting @DOMAIN resolves the control's native domain"""
        self.mock_pio.control_domain_type.return_value = 3
        self.mock_topo.domain_name.side_effect = lambda d: 'package' if d == 3 else d
        test_grid = grid.ControlGrid(['--sweep', 'cpu-freq'])
        self.mock_pio.control_domain_type.assert_any_call('CPU_FREQUENCY_MAX_CONTROL')
        self.assertIn('package', test_grid.domain_type)

    def test_sweep_merge_repeated_control(self):
        """Repeating a control merges its override fields"""
        test_grid = grid.ControlGrid([
            '--sweep', 'cpu-freq@package=1200000::',
            '--sweep', 'cpu-freq@package=:1800000:100000',
        ])
        self.assertEqual(
            test_grid.range_overrides['cpu_frequency'],
            {'min': 1200000.0, 'max': 1800000.0, 'step': 100000.0})

    def test_list_controls_flag_sets_mode(self):
        """--list-controls sets the flag and does not require --sweep"""
        test_grid = grid.ControlGrid(['--list-controls'])
        self.assertTrue(test_grid.list_controls)
        output = test_grid.run()
        self.assertIn('CONTROL', output)
        self.assertIn('cpu-freq', output)

    def test_unknown_control_raises(self):
        """An unknown --sweep control raises a clear error"""
        with self.assertRaises(ValueError) as context:
            grid.ControlGrid(['--sweep', 'cpu-frq@package'])
        self.assertIn('--list-controls', str(context.exception))

    def _set_cpu_power_signals(self, minimum, tdp):
        self.mock_pio.read_signal.side_effect = lambda signal, domain, idx: float({
            'CPU_POWER_MIN_AVAIL': minimum,
            'CPU_POWER_LIMIT_DEFAULT': tdp,
        }.get(signal, 1000.0))

    def _listed_cpu_power_range(self, test_grid):
        rows = [line.split() for line in test_grid.list_controls_str().splitlines()]
        row = next(row for row in rows if row[0] == 'cpu-power')
        return float(row[3]), float(row[4])

    def test_cpu_power_lowest_grid_point_is_listed_minimum(self):
        """The lowest cpu-power grid point is the minimum that --list-controls shows"""
        # With no hardware minimum, CPU_POWER_MIN_AVAIL is half of a 500 W TDP
        self._set_cpu_power_signals(250, 500)
        test_grid = grid.ControlGrid(['--sweep', 'cpu-power@package'])
        settings = test_grid.get_grid_data()[0]['settings']
        self.assertEqual(len(settings), 251)
        self.assertEqual(settings[0], 250)
        self.assertEqual(settings[-1], 500)
        self.assertEqual(test_grid.get_config([0, 0]),
                         [('POWERCAP::CPU_POWER_LIMIT', 'package', 0, 250),
                          ('POWERCAP::CPU_POWER_LIMIT', 'package', 1, 250)])
        self.assertEqual(self._listed_cpu_power_range(test_grid),
                         (settings[0], settings[-1]))

    def test_cpu_power_odd_watt_tdp_builds_grid(self):
        """Half of an odd-watt TDP is a fractional minimum that still builds a grid"""
        self._set_cpu_power_signals(112.5, 225)
        test_grid = grid.ControlGrid(['--sweep', 'cpu-power@package'])
        settings = test_grid.get_grid_data()[0]['settings']
        # Rounding up keeps the minimum from falling below the signal
        self.assertEqual(settings[0], 113)
        self.assertEqual(settings[-1], 225)
        self.assertEqual(len(settings), 113)
        self.assertEqual(self._listed_cpu_power_range(test_grid),
                         (settings[0], settings[-1]))

    def test_cpu_power_auto_bounds_round_inward(self):
        """An automatic minimum is rounded up to a whole step from the maximum"""
        for minimum, maximum, expected in [(250, 500, (250, 500)),
                                           (112.5, 225, (113, 225)),
                                           (0, 225.5, (0.5, 225.5)),
                                           (0, 0, (0, 0)),
                                           # A range that the step already spans is left alone
                                           (50.25, 76.25, (50.25, 76.25))]:
            with self.subTest(minimum=minimum, maximum=maximum):
                self._set_cpu_power_signals(minimum, maximum)
                test_grid = grid.ControlGrid(['--sweep', 'cpu-power@package'])
                settings = test_grid.get_grid_data()[0]['settings']
                self.assertEqual((settings[0], settings[-1]), expected)

    def test_cpu_power_explicit_bounds_are_not_rounded(self):
        """Bounds given to --sweep are used as written"""
        self._set_cpu_power_signals(112.5, 225)
        test_grid = grid.ControlGrid(['--sweep', 'cpu-power@package=100.5:200.5:1'])
        settings = test_grid.get_grid_data()[0]['settings']
        self.assertEqual((settings[0], settings[-1]), (100.5, 200.5))

    def test_cpu_power_step_override_keeps_a_fractional_minimum(self):
        """A step override that spans the detected range leaves a fractional minimum alone"""
        self._set_cpu_power_signals(112.5, 225)
        test_grid = grid.ControlGrid(['--sweep', 'cpu-power@package=::2.5'])
        settings = test_grid.get_grid_data()[0]['settings']
        self.assertEqual((settings[0], settings[-1]), (112.5, 225))
        self.assertEqual(len(settings), 46)

    def test_cpu_power_maximum_override_keeps_a_fractional_minimum(self):
        """A maximum override that the step reaches from the minimum leaves the minimum alone"""
        self._set_cpu_power_signals(112.5, 225)
        test_grid = grid.ControlGrid(['--sweep', 'cpu-power@package=:200.5:'])
        settings = test_grid.get_grid_data()[0]['settings']
        self.assertEqual((settings[0], settings[-1]), (112.5, 200.5))
        self.assertEqual(len(settings), 89)

    def test_cpu_power_automatic_bound_aligns_to_explicit_bound(self):
        """An automatic bound that the step cannot reach from an explicit bound is rounded inward"""
        self._set_cpu_power_signals(112.5, 225)
        for spec, expected in [('cpu-power@package=:200:', (113, 200)),
                               ('cpu-power@package=150.5::', (150.5, 224.5))]:
            with self.subTest(spec=spec):
                test_grid = grid.ControlGrid(['--sweep', spec])
                settings = test_grid.get_grid_data()[0]['settings']
                self.assertEqual((settings[0], settings[-1]), expected)

    def test_cpu_power_step_override_moves_only_the_minimum(self):
        """A step override that cannot span the detected range keeps the maximum"""
        self._set_cpu_power_signals(250, 500)
        test_grid = grid.ControlGrid(['--sweep', 'cpu-power@package=::7'])
        settings = test_grid.get_grid_data()[0]['settings']
        self.assertEqual((settings[0], settings[-1]), (255, 500))
        self.assertEqual(len(settings), 36)

    def test_cpu_power_step_that_nearly_divides_the_range_builds_a_grid(self):
        """Both bounds are on one step lattice, so a near-integer step count cannot split them"""
        # 7.25806452 W is 225 W / 31 rounded to eight digits
        self._set_cpu_power_signals(112.5, 225)
        test_grid = grid.ControlGrid(['--sweep', 'cpu-power@package=::7.25806452'])
        settings = test_grid.get_grid_data()[0]['settings']
        self.assertEqual(len(settings), 16)
        self.assertAlmostEqual(settings[0], 116.1290322)
        self.assertEqual(settings[-1], 225)

    def test_cpu_power_step_keeps_the_tdp_in_the_grid(self):
        """A large step moves the minimum, so the TDP stays a grid point"""
        self._set_cpu_power_signals(112.5, 225)
        test_grid = grid.ControlGrid(['--sweep', 'cpu-power@package=::100'])
        self.assertEqual(test_grid.get_grid_data()[0]['settings'], [125, 225])

    def test_cpu_power_step_larger_than_the_range_is_rejected(self):
        """A range with no whole step in it is rejected with the step and the range"""
        for spec, low, high in [('cpu-power@package=::600', 250, 500),
                                ('cpu-power@package=:260:100', 250, 260),
                                ('cpu-power@package=490::100', 490, 500)]:
            with self.subTest(spec=spec):
                self._set_cpu_power_signals(250, 500)
                with self.assertRaises(ValueError) as context:
                    grid.ControlGrid(['--sweep', spec])
                step = spec.rsplit(':', 1)[1]
                self.assertEqual(f'Grid for cpu_power has a step of {step} W, which is larger '
                                 f'than the range from {low} W to {high} W.',
                                 str(context.exception))

    def test_cpu_power_reversed_bounds_are_reported_as_given(self):
        """A maximum below the minimum is still reported as reversed"""
        self._set_cpu_power_signals(250, 500)
        with self.assertRaises(ValueError) as context:
            grid.ControlGrid(['--sweep', 'cpu-power@package=:200:'])
        self.assertIn('maximum less than minimum', str(context.exception))

    def test_grid_validation_uses_the_alignment_whole_step_check(self):
        """Validation uses the same whole-step check as the alignment"""
        self._set_cpu_power_signals(250, 500)
        with mock.patch('geopmdpy.grid._is_whole', return_value=True):
            grid.ControlGrid(['--sweep', 'cpu-power@package=::7'])

    def test_cpu_power_minimum_is_listed_without_a_readable_maximum(self):
        """An unreadable TDP does not hide the minimum"""
        def read_signal(signal, domain, idx):
            if signal == 'CPU_POWER_LIMIT_DEFAULT':
                raise RuntimeError('unavailable')
            return 112.5
        self.mock_pio.read_signal.side_effect = read_signal
        test_grid = grid.ControlGrid(['--list-controls'])
        self.assertEqual(test_grid.get_minimum('cpu_power', 'package'), 112.5)
        with self.assertRaises(RuntimeError):
            test_grid.get_maximum('cpu_power', 'package')


class TestFrequencySweepValidation(TestCase):
    """A frequency sweep is checked against the hardware range and step (issue #4087)."""

    HARDWARE = {
        'CPU_FREQUENCY_MIN_AVAIL': 800e6,
        'CPU_FREQUENCY_MAX_AVAIL': 3.9e9,
        'CPU_FREQUENCY_STICKER': 2.1e9,
        'CPU_FREQUENCY_STEP': 100e6,
        'CPU_UNCORE_FREQUENCY_MAX_CONTROL': 2.5e9,
        'UNCORE::INITIAL_MIN_FREQ_KHZ': 800e6,
        'UNCORE::INITIAL_MAX_FREQ_KHZ': 2.5e9,
        'GPU_CORE_FREQUENCY_MIN_AVAIL': 400e6,
        'GPU_CORE_FREQUENCY_MAX_AVAIL': 1.6e9,
        'GPU_CORE_FREQUENCY_STEP': 50e6,
    }
    # The signal of each default range value, the --sweep that reads it, and the value's name
    DEFAULTS = (
        ('CPU_FREQUENCY_MIN_AVAIL', 'cpu-freq', 'minimum'),
        ('CPU_FREQUENCY_STICKER', 'cpu-freq', 'maximum'),
        ('CPU_FREQUENCY_STEP', 'cpu-freq', 'step'),
        ('UNCORE::INITIAL_MIN_FREQ_KHZ', 'uncore-freq', 'minimum'),
        ('CPU_UNCORE_FREQUENCY_MAX_CONTROL', 'uncore-freq', 'maximum'),
        ('GPU_CORE_FREQUENCY_MIN_AVAIL', 'gpu-freq', 'minimum'),
        ('GPU_CORE_FREQUENCY_MAX_AVAIL', 'gpu-freq', 'maximum'),
        ('GPU_CORE_FREQUENCY_STEP', 'gpu-freq', 'step'),
    )

    def setUp(self):
        for target in ('topo', 'pio'):
            patcher = mock.patch(f'geopmdpy.grid.{target}')
            setattr(self, f'mock_{target}', patcher.start())
            self.addCleanup(patcher.stop)
        self.mock_topo.num_domain.return_value = 1
        self.mock_topo.domain_name.side_effect = lambda domain: domain
        self.mock_pio.control_domain_type.return_value = 'board'
        # The number of instances of each domain that is not named after a signal
        self.instances = {}
        self.set_signals({})

    def set_signals(self, changes):
        """Serve HARDWARE updated with changes.

        A value of None makes a signal unreadable, and a list gives one reading
        for each instance of the signal's domain.
        """
        values = {**self.HARDWARE, **changes}

        def read_signal(signal, domain, idx):
            reading = values.get(signal)
            if isinstance(reading, list):
                reading = reading[idx]
            if reading is None:
                raise RuntimeError(f'{signal} is unavailable')
            return float(reading)

        def num_domain(domain):
            if domain in self.instances:
                return self.instances[domain]
            # The native domain of a signal is named after the signal
            reading = values.get(domain)
            return len(reading) if isinstance(reading, list) else mock.DEFAULT

        def domain_nested(inner, outer, outer_idx):
            # Each instance of the outer domain holds an equal share of the inner instances
            inner_count = self.mock_topo.num_domain(inner)
            outer_count = self.mock_topo.num_domain(outer)
            if inner_count < outer_count:
                raise RuntimeError(f'{inner} is not within {outer}')
            share = inner_count // outer_count
            return list(range(outer_idx * share, (outer_idx + 1) * share))
        self.mock_pio.read_signal.side_effect = read_signal
        self.mock_pio.signal_domain_type.side_effect = lambda signal: signal
        self.mock_topo.num_domain.side_effect = num_domain
        self.mock_topo.domain_nested.side_effect = domain_nested

    def settings(self, sweep):
        return grid.ControlGrid(['--sweep', sweep]).get_grid_data()[0]['settings']

    def error(self, sweep):
        with self.assertRaises(ValueError) as context:
            grid.ControlGrid(['--sweep', sweep])
        return str(context.exception)

    def test_issue_example_reports_native_step_and_a_valid_sweep(self):
        self.assertEqual(
            "--sweep uncore-freq@board=800MHz:2.5GHz:850MHz cannot be applied exactly:\n"
            "  step 850 MHz is not a multiple of the native step 100 MHz\n"
            "  hardware: min 800 MHz (UNCORE::INITIAL_MIN_FREQ_KHZ), "
            "max 2.5 GHz (UNCORE::INITIAL_MAX_FREQ_KHZ), step 100 MHz (CPU_FREQUENCY_STEP)\n"
            "  closest valid: --sweep uncore-freq@board=800MHz:2.4GHz:800MHz",
            self.error('uncore-freq@board=800000000:2500000000:850000000'))

    def test_min_between_two_steps_names_both_neighbours(self):
        message = self.error('cpu-freq@board=1650000000:2100000000:100000000')
        self.assertIn("min 1.65 GHz is not on the hardware step grid; "
                      "the nearest valid values are 1.6 GHz and 1.7 GHz", message)
        # The alternative stays inside the requested range, so the minimum rounds up
        self.assertIn("closest valid: --sweep cpu-freq@board=1.7GHz:2.1GHz:100MHz", message)

    def test_max_off_the_step_grid_is_reported_with_the_uneven_division(self):
        message = self.error('uncore-freq@board=:2450000000:')
        self.assertIn("max 2.45 GHz is not on the hardware step grid; "
                      "the nearest valid values are 2.4 GHz and 2.5 GHz", message)
        self.assertIn("max - min (1.65 GHz) is not evenly divisible by step size 100 MHz", message)
        self.assertIn("closest valid: --sweep uncore-freq@board=800MHz:2.4GHz:100MHz", message)

    def test_uneven_division_is_reported_beside_an_off_grid_min(self):
        # Moving the min to either neighbour, 800 or 900 MHz, still leaves the span uneven
        self.assertEqual(
            "--sweep cpu-freq@board=850MHz:2.1GHz:500MHz cannot be applied exactly:\n"
            "  min 850 MHz is not on the hardware step grid; "
            "the nearest valid values are 800 MHz and 900 MHz\n"
            "  max - min (1.25 GHz) is not evenly divisible by step size 500 MHz\n"
            "  hardware: min 800 MHz (CPU_FREQUENCY_MIN_AVAIL), "
            "max 3.9 GHz (CPU_FREQUENCY_MAX_AVAIL), step 100 MHz (CPU_FREQUENCY_STEP)\n"
            "  closest valid: --sweep cpu-freq@board=900MHz:1.9GHz:500MHz",
            self.error('cpu-freq@board=850000000:2100000000:500000000'))

    def test_range_outside_the_hardware_is_reported_for_min_and_max(self):
        message = self.error('cpu-freq@board=500000000:4000000000:100000000')
        self.assertIn("min 500 MHz is below the hardware minimum 800 MHz", message)
        self.assertIn("max 4 GHz is above the hardware maximum 3.9 GHz", message)
        self.assertIn("closest valid: --sweep cpu-freq@board=800MHz:3.9GHz:100MHz", message)

    def test_sweep_into_the_turbo_range_is_accepted(self):
        settings = self.settings('cpu-freq@board=2100000000:3900000000:100000000')
        self.assertEqual(19, len(settings))
        self.assertEqual(3.9e9, settings[-1])

    def test_default_ranges_are_valid(self):
        self.assertEqual([800e6 + 100e6 * idx for idx in range(14)],
                         self.settings('cpu-freq@board'))
        uncore = self.settings('uncore-freq@board')
        self.assertEqual(18, len(uncore))
        self.assertEqual(2.5e9, uncore[-1])

    def test_uneven_division_can_be_the_only_failure(self):
        message = self.error('cpu-freq@board=800000000:2000000000:500000000')
        self.assertIn("  max - min (1.2 GHz) is not evenly divisible by step size 500 MHz\n", message)
        self.assertNotIn("not a multiple", message)
        self.assertNotIn("hardware step grid", message)
        self.assertIn("closest valid: --sweep cpu-freq@board=800MHz:1.8GHz:500MHz", message)

    def test_all_failures_are_reported_together(self):
        self.assertEqual(
            "--sweep cpu-freq@board=500MHz:4GHz:150MHz cannot be applied exactly:\n"
            "  step 150 MHz is not a multiple of the native step 100 MHz\n"
            "  min 500 MHz is below the hardware minimum 800 MHz\n"
            "  max 4 GHz is above the hardware maximum 3.9 GHz\n"
            "  max - min (3.5 GHz) is not evenly divisible by step size 150 MHz\n"
            "  hardware: min 800 MHz (CPU_FREQUENCY_MIN_AVAIL), "
            "max 3.9 GHz (CPU_FREQUENCY_MAX_AVAIL), step 100 MHz (CPU_FREQUENCY_STEP)\n"
            "  closest valid: --sweep cpu-freq@board=800MHz:3.9GHz:100MHz",
            self.error('cpu-freq@board=500000000:4000000000:150000000'))

    def test_step_smaller_than_the_native_step_is_rounded_up_to_it(self):
        message = self.error('cpu-freq@board=800000000:900000000:50000000')
        self.assertIn("step 50 MHz is not a multiple of the native step 100 MHz", message)
        self.assertIn("closest valid: --sweep cpu-freq@board=800MHz:900MHz:100MHz", message)

    def test_step_larger_than_the_span_suggests_the_two_end_points(self):
        message = self.error('cpu-freq@board=800000000:1200000000:900000000')
        self.assertIn("closest valid: --sweep cpu-freq@board=800MHz:1.2GHz:400MHz", message)

    def test_suggestion_of_a_single_setting_is_labelled(self):
        # Only 900 MHz is on the hardware step grid between 850 and 950 MHz
        message = self.error('cpu-freq@board=850000000:950000000:100000000')
        self.assertTrue(message.endswith(
            "closest valid: --sweep cpu-freq@board=900MHz:900MHz:100MHz "
            "(single-point grid; geopmopt needs a wider range to optimize)"), message)
        self.assertEqual([900e6], self.settings('cpu-freq@board=900MHz:900MHz:100MHz'))

    def test_no_alternative_when_nothing_fits_inside_the_hardware_range(self):
        message = self.error('uncore-freq@board=3000000000:4000000000:100000000')
        self.assertIn("min 3 GHz is above the hardware maximum 2.5 GHz", message)
        self.assertNotIn("closest valid", message)

    def test_uncore_default_minimum_is_the_uncore_hardware_minimum(self):
        # The core minimum is 800 MHz, but the uncore cannot go below 1.2 GHz
        self.set_signals({'UNCORE::INITIAL_MIN_FREQ_KHZ': 1.2e9})
        settings = self.settings('uncore-freq@board')
        self.assertEqual(1.2e9, settings[0])
        self.assertEqual(2.5e9, settings[-1])
        self.assertEqual(14, len(settings))

    def test_uncore_default_minimum_that_is_unusable_is_an_error(self):
        # There is no fallback: the 800 MHz core minimum is not the uncore minimum
        for unusable, cause in ((None, 'UNCORE::INITIAL_MIN_FREQ_KHZ is unavailable'),
                                (0, 'reads 0 at '),
                                (float('nan'), 'reads nan at ')):
            with self.subTest(uncore_minimum=unusable):
                self.set_signals({'UNCORE::INITIAL_MIN_FREQ_KHZ': unusable})
                with self.assertRaises(RuntimeError) as context:
                    grid.ControlGrid(['--sweep', 'uncore-freq@board'])
                message = str(context.exception)
                self.assertTrue(message.startswith(
                    'uncore-freq: the default minimum UNCORE::INITIAL_MIN_FREQ_KHZ is not usable\n'))
                self.assertIn('\n  cause: ', message)
                self.assertIn(cause, message)
                self.assertIn('check with: geopmread UNCORE::INITIAL_MIN_FREQ_KHZ ', message)
                self.assertIn('--sweep uncore-freq@board=MIN:MAX[:STEP]', message)

    def test_explicit_uncore_minimum_does_not_need_the_default(self):
        self.set_signals({'UNCORE::INITIAL_MIN_FREQ_KHZ': None})
        with self.assertLogs('geopmdpy.grid', level='WARNING') as logs:
            settings = self.settings('uncore-freq@board=1200000000::')
        self.assertEqual(1.2e9, settings[0])
        self.assertEqual(2.5e9, settings[-1])
        self.assertEqual(14, len(settings))
        self.assertIn('minimum (UNCORE::INITIAL_MIN_FREQ_KHZ)', logs.output[0])

    def test_uncore_minimum_in_list_controls_matches_the_default(self):
        self.set_signals({'UNCORE::INITIAL_MIN_FREQ_KHZ': 1.2e9})
        row = [line for line in grid.ControlGrid(['--list-controls']).list_controls_str().splitlines()
               if line.startswith('uncore-freq')][0]
        self.assertEqual('1.2e+09', row.split()[3])

    def test_unusable_uncore_minimum_is_n_a_in_list_controls(self):
        self.set_signals({'UNCORE::INITIAL_MIN_FREQ_KHZ': None})
        row = [line for line in grid.ControlGrid(['--list-controls']).list_controls_str().splitlines()
               if line.startswith('uncore-freq')][0]
        self.assertEqual('n/a', row.split()[3])
        # The other fields are still resolved
        self.assertEqual('2.5e+09', row.split()[4])

    def test_unusable_default_is_n_a_in_list_controls(self):
        columns = {'minimum': 3, 'maximum': 4, 'step': 5}
        for signal, alias, name in self.DEFAULTS:
            for unusable in (float('nan'), 0, None):
                with self.subTest(signal=signal, unusable=unusable):
                    self.set_signals({signal: unusable})
                    rows = [line.split() for line in
                            grid.ControlGrid(['--list-controls']).list_controls_str().splitlines()]
                    row = [fields for fields in rows if fields[0] == alias][0]
                    self.assertEqual('n/a', row[columns[name]])

    def test_auto_detected_maximum_is_validated_and_named(self):
        self.set_signals({'CPU_UNCORE_FREQUENCY_MAX_CONTROL': 2.6e9})
        message = self.error('uncore-freq@board')
        self.assertIn("max 2.6 GHz (auto-detected from CPU_UNCORE_FREQUENCY_MAX_CONTROL) "
                      "is above the hardware maximum 2.5 GHz", message)
        self.assertIn("closest valid: --sweep uncore-freq@board=800MHz:2.5GHz:100MHz", message)

    def test_valid_values_are_exact_multiples_of_the_native_step(self):
        self.set_signals({'CPU_FREQUENCY_MAX_AVAIL': 5e9})
        # The text 4.1GHz parses to a value that is not a whole number of Hz
        self.assertEqual(4099999999.9999995, grid.parse_quantity('4.1GHz', 'frequency'))
        self.assertEqual([3.9e9, 4e9, 4.1e9],
                         self.settings('cpu-freq@board=3.9GHz:4.1GHz:100MHz'))

    def test_single_point_sweep_on_the_step_grid_is_accepted(self):
        self.assertEqual([1.2e9], self.settings('cpu-freq@board=1200000000:1200000000:100000000'))

    def test_unreadable_hardware_range_is_skipped_with_a_warning(self):
        self.set_signals({'UNCORE::INITIAL_MIN_FREQ_KHZ': None,
                          'UNCORE::INITIAL_MAX_FREQ_KHZ': None})
        with self.assertLogs('geopmdpy.grid', level='WARNING') as logs:
            settings = self.settings('uncore-freq@board=800000000:3000000000:100000000')
        self.assertEqual(23, len(settings))
        self.assertEqual(1, len(logs.records))
        self.assertIn('minimum (UNCORE::INITIAL_MIN_FREQ_KHZ), '
                      'maximum (UNCORE::INITIAL_MAX_FREQ_KHZ)', logs.output[0])
        # Without a hardware minimum the step grid starts at 0, so 850 MHz is off it
        with self.assertLogs('geopmdpy.grid', level='WARNING'):
            message = self.error('uncore-freq@board=850000000:2000000000:100000000')
        self.assertIn("min 850 MHz is not on the hardware step grid; "
                      "the nearest valid values are 800 MHz and 900 MHz", message)
        self.assertIn("hardware: min unknown (UNCORE::INITIAL_MIN_FREQ_KHZ), "
                      "max unknown (UNCORE::INITIAL_MAX_FREQ_KHZ), "
                      "step 100 MHz (CPU_FREQUENCY_STEP)", message)

    def test_hardware_limit_that_reads_zero_is_unknown(self):
        self.set_signals({'UNCORE::INITIAL_MAX_FREQ_KHZ': 0})
        with self.assertLogs('geopmdpy.grid', level='WARNING') as logs:
            settings = self.settings('uncore-freq@board=800000000:3000000000:100000000')
        self.assertEqual(3e9, settings[-1])
        self.assertIn('maximum (UNCORE::INITIAL_MAX_FREQ_KHZ)', logs.output[0])

    def test_unreadable_native_step_skips_the_step_checks(self):
        self.set_signals({'CPU_FREQUENCY_STEP': None})
        with self.assertLogs('geopmdpy.grid', level='WARNING') as logs:
            settings = self.settings('cpu-freq@board=1000000000:2000000000:250000000')
        self.assertEqual([1e9, 1.25e9, 1.5e9, 1.75e9, 2e9], settings)
        self.assertIn('step (CPU_FREQUENCY_STEP)', logs.output[0])

    def test_warning_is_not_repeated_for_every_domain_instance(self):
        self.mock_topo.num_domain.return_value = 4
        self.set_signals({'CPU_FREQUENCY_STEP': None})
        with self.assertLogs('geopmdpy.grid', level='WARNING') as logs:
            test_grid = grid.ControlGrid(
                ['--sweep', 'cpu-freq@board=1000000000:2000000000:250000000'])
        self.assertEqual(4, len(test_grid.get_grid_data()))
        self.assertEqual(1, len(logs.records))

    def test_gpu_step_off_the_reported_step_only_warns(self):
        with self.assertLogs('geopmdpy.grid', level='WARNING') as logs:
            settings = self.settings('gpu-freq@board=400000000:1600000000:75000000')
        # The values are passed through instead of being rounded to the reported step
        self.assertEqual([400e6 + 75e6 * idx for idx in range(17)], settings)
        self.assertIn('step 75 MHz is not a multiple of the native step 50 MHz', logs.output[0])
        self.assertIn('may not match the hardware steps', logs.output[0])

    def test_gpu_min_off_the_reported_step_only_warns(self):
        with self.assertLogs('geopmdpy.grid', level='WARNING') as logs:
            settings = self.settings('gpu-freq@board=425000000:1575000000:50000000')
        self.assertEqual([425e6 + 50e6 * idx for idx in range(24)], settings)
        self.assertIn('min 425 MHz is not on the hardware step grid; '
                      'the nearest valid values are 400 MHz and 450 MHz', logs.output[0])

    def test_gpu_range_outside_the_hardware_is_an_error(self):
        message = self.error('gpu-freq@board=200000000:1600000000:50000000')
        self.assertIn("min 200 MHz is below the hardware minimum 400 MHz", message)
        self.assertIn("closest valid: --sweep gpu-freq@board=400MHz:1.6GHz:50MHz", message)

    def test_uncore_default_minimum_is_the_highest_minimum_of_the_packages(self):
        # Their board average, 850 MHz, is below one minimum and off the step grid
        self.set_signals({'UNCORE::INITIAL_MIN_FREQ_KHZ': [800e6, 900e6]})
        settings = self.settings('uncore-freq@board')
        self.assertEqual(900e6, settings[0])
        self.assertEqual(2.5e9, settings[-1])
        self.assertEqual(17, len(settings))

    def test_every_default_is_the_value_valid_on_every_instance(self):
        self.set_signals({'CPU_FREQUENCY_STICKER': [2.1e9, 2.0e9],
                          'CPU_UNCORE_FREQUENCY_MAX_CONTROL': [2.5e9, 2.3e9],
                          'GPU_CORE_FREQUENCY_MIN_AVAIL': [400e6, 500e6],
                          'GPU_CORE_FREQUENCY_MAX_AVAIL': [1.6e9, 1.5e9],
                          'GPU_CORE_FREQUENCY_STEP': [50e6, 100e6]})
        # The lowest maximum
        self.assertEqual(2.0e9, self.settings('cpu-freq@board')[-1])
        self.assertEqual(2.3e9, self.settings('uncore-freq@board')[-1])
        # The highest minimum and step, and the lowest maximum
        self.assertEqual([500e6 + 100e6 * idx for idx in range(11)], self.settings('gpu-freq@board'))

    def test_default_that_is_unusable_at_one_instance_is_an_error(self):
        for signal, alias, name in self.DEFAULTS:
            for unusable in (float('nan'), 0, None):
                with self.subTest(signal=signal, unusable=unusable):
                    self.set_signals({signal: [self.HARDWARE[signal], unusable]})
                    with self.assertRaises(RuntimeError) as context:
                        grid.ControlGrid(['--sweep', f'{alias}@board'])
                    message = str(context.exception)
                    self.assertTrue(message.startswith(
                        f'{alias}: the default {name} {signal} is not usable\n'))
                    self.assertIn(f' at {signal} 1', message)

    def test_hardware_range_is_the_range_common_to_every_instance(self):
        self.set_signals({'UNCORE::INITIAL_MIN_FREQ_KHZ': [800e6, 900e6],
                          'UNCORE::INITIAL_MAX_FREQ_KHZ': [2.5e9, 2.4e9]})
        message = self.error('uncore-freq@board=800000000:2500000000:100000000')
        self.assertIn("min 800 MHz is below the hardware minimum 900 MHz", message)
        self.assertIn("max 2.5 GHz is above the hardware maximum 2.4 GHz", message)
        self.assertIn("hardware: min 900 MHz (UNCORE::INITIAL_MIN_FREQ_KHZ, highest of 800 MHz, 900 MHz), "
                      "max 2.4 GHz (UNCORE::INITIAL_MAX_FREQ_KHZ, lowest of 2.4 GHz, 2.5 GHz), "
                      "step 100 MHz (CPU_FREQUENCY_STEP)", message)
        self.assertIn("closest valid: --sweep uncore-freq@board=900MHz:2.4GHz:100MHz", message)
        self.assertEqual(16, len(self.settings('uncore-freq@board=900000000:2400000000:100000000')))

    def test_gpu_range_is_the_range_common_to_every_gpu(self):
        self.set_signals({'GPU_CORE_FREQUENCY_MIN_AVAIL': [400e6, 500e6],
                          'GPU_CORE_FREQUENCY_MAX_AVAIL': [1.6e9, 1.5e9]})
        message = self.error('gpu-freq@board=400000000:1600000000:50000000')
        self.assertIn("min 400 MHz is below the hardware minimum 500 MHz", message)
        self.assertIn("max 1.6 GHz is above the hardware maximum 1.5 GHz", message)
        self.assertIn("min 500 MHz (GPU_CORE_FREQUENCY_MIN_AVAIL, highest of 400 MHz, 500 MHz)", message)
        self.assertIn("closest valid: --sweep gpu-freq@board=500MHz:1.5GHz:50MHz", message)

    def test_each_gpu_gets_the_default_grid_of_its_own_range(self):
        # The ranges of the two GPUs have nothing in common
        self.mock_pio.control_domain_type.return_value = 'gpu'
        self.instances['gpu'] = 2
        self.set_signals({'GPU_CORE_FREQUENCY_MIN_AVAIL': [400e6, 1e9],
                          'GPU_CORE_FREQUENCY_MAX_AVAIL': [800e6, 1.4e9],
                          'GPU_CORE_FREQUENCY_STEP': [50e6, 100e6]})
        data = grid.ControlGrid(['--sweep', 'gpu-freq@gpu']).get_grid_data()
        self.assertEqual([0, 1], [dim['domain_idx'] for dim in data])
        self.assertEqual([400e6 + 50e6 * idx for idx in range(9)], data[0]['settings'])
        self.assertEqual([1e9 + 100e6 * idx for idx in range(5)], data[1]['settings'])

    def test_gpu_is_checked_against_its_own_hardware_range(self):
        self.mock_pio.control_domain_type.return_value = 'gpu'
        self.instances['gpu'] = 2
        self.set_signals({'GPU_CORE_FREQUENCY_MIN_AVAIL': [400e6, 1e9],
                          'GPU_CORE_FREQUENCY_MAX_AVAIL': [1.2e9, 1.4e9]})
        # The first GPU takes this range, and the second GPU is the one that does not
        message = self.error('gpu-freq@gpu=500000000:900000000:50000000')
        self.assertIn("min 500 MHz is below the hardware minimum 1 GHz", message)
        self.assertIn("hardware: min 1 GHz (GPU_CORE_FREQUENCY_MIN_AVAIL), "
                      "max 1.4 GHz (GPU_CORE_FREQUENCY_MAX_AVAIL), "
                      "step 50 MHz (GPU_CORE_FREQUENCY_STEP)", message)
        data = grid.ControlGrid(['--sweep', 'gpu-freq@gpu=1000000000:1200000000:50000000']).get_grid_data()
        self.assertEqual([[1e9 + 50e6 * idx for idx in range(5)]] * 2,
                         [dim['settings'] for dim in data])

    def test_each_package_gets_the_default_grid_of_its_own_range(self):
        self.mock_pio.control_domain_type.return_value = 'package'
        self.instances['package'] = 2
        self.set_signals({'UNCORE::INITIAL_MAX_FREQ_KHZ': [2.5e9, 2.3e9],
                          'CPU_UNCORE_FREQUENCY_MAX_CONTROL': [2.5e9, 2.3e9]})
        data = grid.ControlGrid(['--sweep', 'uncore-freq@package']).get_grid_data()
        self.assertEqual([2.5e9, 2.3e9], [dim['settings'][-1] for dim in data])
        self.assertEqual([18, 16], [len(dim['settings']) for dim in data])

    def test_cpu_is_checked_against_the_hardware_range_of_its_package(self):
        # The maximum is a limit of the package, which holds two of the four CPUs
        self.mock_pio.control_domain_type.return_value = 'cpu'
        self.instances['cpu'] = 4
        self.set_signals({'CPU_FREQUENCY_MAX_AVAIL': [3.9e9, 3.5e9]})
        message = self.error('cpu-freq@cpu=3600000000:3700000000:100000000')
        self.assertIn("max 3.7 GHz is above the hardware maximum 3.5 GHz", message)
        self.assertIn("max 3.5 GHz (CPU_FREQUENCY_MAX_AVAIL)", message)
        settings = grid.ControlGrid(['--sweep', 'cpu-freq@cpu=3400000000:3500000000:100000000']).get_grid_data()
        self.assertEqual(4, len(settings))

    def test_warning_is_not_repeated_for_every_gpu(self):
        self.mock_pio.control_domain_type.return_value = 'gpu'
        self.instances['gpu'] = 2
        self.set_signals({'GPU_CORE_FREQUENCY_STEP': [50e6, 50e6]})
        with self.assertLogs('geopmdpy.grid', level='WARNING') as logs:
            data = grid.ControlGrid(['--sweep', 'gpu-freq@gpu=400000000:1600000000:75000000']).get_grid_data()
        self.assertEqual(2, len(data))
        self.assertEqual(1, len(logs.records))

    def test_instances_whose_minima_share_no_step_grid_are_an_error(self):
        self.set_signals({'UNCORE::INITIAL_MIN_FREQ_KHZ': [800e6, 850e6]})
        for sweep in ('uncore-freq@board', 'uncore-freq@board=1000000000:2000000000:100000000'):
            with self.subTest(sweep=sweep):
                with self.assertRaises(ValueError) as context:
                    grid.ControlGrid(['--sweep', sweep])
                self.assertEqual(
                    "uncore-freq: no value is on the hardware step grid of every instance, "
                    "because UNCORE::INITIAL_MIN_FREQ_KHZ reads 800 MHz, 850 MHz, which are "
                    "not a whole number of native steps (100 MHz) apart", str(context.exception))

    def test_gpu_with_one_clock_keeps_its_frequency(self):
        # Its step is NaN, and a single value does not depend on a step
        self.set_signals({'GPU_CORE_FREQUENCY_MIN_AVAIL': 1.2e9,
                          'GPU_CORE_FREQUENCY_MAX_AVAIL': 1.2e9,
                          'GPU_CORE_FREQUENCY_STEP': float('nan')})
        with self.assertLogs('geopmdpy.grid', level='WARNING') as logs:
            settings = self.settings('gpu-freq@board')
        self.assertEqual([1.2e9], settings)
        self.assertIn('step (GPU_CORE_FREQUENCY_STEP)', logs.output[0])

    def test_single_point_cpu_sweep_is_the_exact_step_value(self):
        self.assertEqual([1.2e9], self.settings('cpu-freq@board=1200000000:1200000000:'))

    def test_gpus_with_different_steps_use_the_highest_step_by_default(self):
        self.set_signals({'GPU_CORE_FREQUENCY_STEP': [50e6, 100e6]})
        self.assertEqual([1.2e9], self.settings('gpu-freq@board=1200000000:1200000000'))
        self.assertEqual([400e6 + 100e6 * idx for idx in range(13)],
                         self.settings('gpu-freq@board=400000000:1600000000'))

    def test_range_of_one_value_without_a_step_is_checked_against_the_hardware(self):
        for sweep, shown, problem in (
                ('2000000000:2000000000', '2GHz:2GHz', 'min 2 GHz is above the hardware maximum 1.6 GHz'),
                ('200000000:200000000', '200MHz:200MHz', 'min 200 MHz is below the hardware minimum 400 MHz')):
            with self.subTest(sweep=sweep):
                message = self.error(f'gpu-freq@board={sweep}')
                self.assertTrue(message.startswith(
                    f'--sweep gpu-freq@board={shown} cannot be applied exactly:\n'), message)
                self.assertIn(problem, message)
                self.assertNotIn(':nan', message)

    def test_range_of_one_value_does_not_read_the_default_step(self):
        for step in (None, 0):
            with self.subTest(step=step):
                self.set_signals({'GPU_CORE_FREQUENCY_STEP': step})
                with self.assertLogs('geopmdpy.grid', level='WARNING') as logs:
                    settings = self.settings('gpu-freq@board=1200000000:1200000000')
                self.assertEqual([1.2e9], settings)
                self.assertIn('step (GPU_CORE_FREQUENCY_STEP)', logs.output[0])
                # A longer range needs the default
                with self.assertRaises((RuntimeError, ValueError)):
                    grid.ControlGrid(['--sweep', 'gpu-freq@board=400000000:1600000000'])

    def test_range_of_one_value_with_a_step_is_checked_like_any_other_range(self):
        with self.assertLogs('geopmdpy.grid', level='WARNING') as logs:
            self.settings('gpu-freq@board=1200000000:1200000000:7000000')
        self.assertIn('step 7 MHz is not a multiple of the native step 50 MHz', logs.output[0])

    def test_suggested_sweep_survives_a_step_that_is_not_a_round_number(self):
        # The average spacing of a GPU's clock list need not be a round number
        self.set_signals({'GPU_CORE_FREQUENCY_STEP': 50e6 / 3})
        message = self.error('gpu-freq@board=1.3GHz:1.34GHz')
        suggestion = re.search(r'closest valid: --sweep (\S+)', message).group(1)
        self.assertEqual(3, len(self.settings(suggestion)))

    def test_sweep_token_is_compact_only_when_it_round_trips(self):
        self.assertEqual('2.4GHz', grid._sweep_token(2.4e9))
        self.assertEqual('800MHz', grid._sweep_token(800e6))
        self.assertEqual('1333333333.3333333', grid._sweep_token(1333333333.3333333))
        self.assertEqual('nan', grid._sweep_token(float('nan')))

    def test_suggested_maximum_stays_inside_the_hardware_range(self):
        # Counting 23.99999952 steps as 24 would suggest a maximum above 1.6 GHz
        message = self.error('gpu-freq@board=400000000:1600000000:50000001')
        suggestion = re.search(r'closest valid: --sweep (\S+)', message).group(1)
        settings = self.settings(suggestion)
        self.assertEqual(24, len(settings))
        self.assertLessEqual(settings[-1], 1.6e9)

    def test_floor_count_ignores_rounding_noise_only(self):
        self.assertEqual(16, grid._floor_count(15.999999999999998))
        self.assertEqual(2, grid._floor_count(2.4))
        self.assertEqual(23, grid._floor_count(23.99999952))

    def test_readable_instances_are_still_checked_when_another_is_unusable(self):
        for unusable in (float('nan'), 0, None):
            with self.subTest(unusable=unusable):
                self.set_signals({'UNCORE::INITIAL_MAX_FREQ_KHZ': [2.5e9, unusable]})
                with self.assertLogs('geopmdpy.grid', level='WARNING') as logs:
                    message = self.error('uncore-freq@board=800000000:3000000000:100000000')
                self.assertIn("max 3 GHz is above the hardware maximum 2.5 GHz", message)
                self.assertIn("unreadable or 0 at UNCORE::INITIAL_MAX_FREQ_KHZ (1 of 2 instances)",
                              logs.output[0])

    def test_unusable_default_range_value_names_its_signal(self):
        for signal, alias, name in self.DEFAULTS:
            for unusable in (float('nan'), 0, None):
                with self.subTest(signal=signal, unusable=unusable):
                    self.set_signals({signal: unusable})
                    with self.assertRaises(RuntimeError) as context:
                        grid.ControlGrid(['--sweep', f'{alias}@board'])
                    if unusable is None:
                        cause = (f"{signal} cannot be read at {signal} 0: {signal} is unavailable\n"
                                 f"  The installed libgeopmd may not provide this signal, or the access "
                                 f"list may not grant it; check with: geopmread {signal} {signal} 0")
                    else:
                        cause = (f"{signal} reads {unusable:g} at {signal} 0, which is not a usable "
                                 f"limit\n  check with: geopmread {signal} {signal} 0")
                    self.assertEqual(
                        f"{alias}: the default {name} {signal} is not usable\n"
                        f"  cause: {cause}\n"
                        f"  To sweep anyway, give the {name} explicitly: "
                        f"--sweep {alias}@board=MIN:MAX[:STEP]", str(context.exception))

    def test_unusable_default_names_the_instance_that_fails(self):
        signal = 'CPU_UNCORE_FREQUENCY_MAX_CONTROL'
        self.set_signals({signal: [2.5e9, 0]})
        with self.assertRaises(RuntimeError) as context:
            grid.ControlGrid(['--sweep', 'uncore-freq@board'])
        # The check reads the instance that fails, not a board average that looks usable
        self.assertIn(f"cause: {signal} reads 0 at {signal} 1, which is not a usable limit\n"
                      f"  check with: geopmread {signal} {signal} 1\n", str(context.exception))

    def test_unreadable_default_names_the_instance_and_suggests_a_grant(self):
        signal = 'UNCORE::INITIAL_MIN_FREQ_KHZ'
        self.set_signals({signal: [800e6, None]})
        with self.assertRaises(RuntimeError) as context:
            grid.ControlGrid(['--sweep', 'uncore-freq@board'])
        self.assertIn(f"cause: {signal} cannot be read at {signal} 1: {signal} is unavailable\n"
                      f"  The installed libgeopmd may not provide this signal, or the access list "
                      f"may not grant it; check with: geopmread {signal} {signal} 1\n",
                      str(context.exception))

    def test_default_that_reads_zero_is_not_blamed_on_a_missing_signal(self):
        self.set_signals({'UNCORE::INITIAL_MIN_FREQ_KHZ': 0})
        with self.assertRaises(RuntimeError) as context:
            grid.ControlGrid(['--sweep', 'uncore-freq@board'])
        self.assertNotIn('may not provide this signal', str(context.exception))
        self.assertNotIn('may not grant', str(context.exception))

    def test_main_prints_the_error_and_fails(self):
        with mock.patch('sys.argv', ['grid.py', '--sweep',
                                     'cpu-freq@board=1650000000:2100000000:100000000']):
            with mock.patch('builtins.print') as mock_print:
                self.assertEqual(1, grid.main())
        self.assertIn('min 1.65 GHz is not on the hardware step grid', mock_print.call_args[0][0])


class TestSweepParsing(TestCase):
    """Unit tests for the --sweep grammar parsers (no pio/topo needed)."""

    def test_parse_quantity_frequency_units(self):
        """Frequency suffixes convert to Hz"""
        self.assertEqual(grid.parse_quantity('2.8GHz', 'frequency'), 2.8e9)
        self.assertEqual(grid.parse_quantity('100MHz', 'frequency'), 1e8)
        self.assertEqual(grid.parse_quantity('500kHz', 'frequency'), 5e5)
        self.assertEqual(grid.parse_quantity('50Hz', 'frequency'), 50.0)

    def test_parse_quantity_power_units(self):
        """Power suffixes convert to Watts"""
        self.assertEqual(grid.parse_quantity('250W', 'power'), 250.0)
        self.assertEqual(grid.parse_quantity('1kW', 'power'), 1000.0)

    def test_parse_quantity_bare_number_raw_units(self):
        """A bare number keeps the control's raw units"""
        self.assertEqual(grid.parse_quantity('2800000000', 'frequency'), 2.8e9)
        self.assertEqual(grid.parse_quantity('250', 'power'), 250.0)

    def test_parse_quantity_case_insensitive(self):
        """Unit suffixes are case-insensitive"""
        self.assertEqual(grid.parse_quantity('2.8ghz', 'frequency'), 2.8e9)
        self.assertEqual(grid.parse_quantity('2.8GHZ', 'frequency'), 2.8e9)
        self.assertEqual(grid.parse_quantity('1KW', 'power'), 1000.0)

    def test_parse_quantity_scientific_notation(self):
        """Scientific notation is accepted for bare numbers"""
        self.assertEqual(grid.parse_quantity('2.8e9', 'frequency'), 2.8e9)

    def test_parse_quantity_unknown_unit(self):
        """An unrecognized unit raises with the canonical list"""
        with self.assertRaises(ValueError) as context:
            grid.parse_quantity('2.8GhZz', 'frequency')
        self.assertIn('unrecognized unit', str(context.exception))
        self.assertIn('GHz', str(context.exception))

    def test_parse_quantity_power_unit_on_frequency(self):
        """A power unit on a frequency control is rejected"""
        with self.assertRaises(ValueError):
            grid.parse_quantity('250W', 'frequency')

    def test_parse_quantity_negative(self):
        """Negative values are rejected"""
        with self.assertRaises(ValueError) as context:
            grid.parse_quantity('-1GHz', 'frequency')
        self.assertIn('must not be negative', str(context.exception))

    def test_parse_quantity_malformed(self):
        """A non-numeric token is rejected"""
        with self.assertRaises(ValueError) as context:
            grid.parse_quantity('abc', 'frequency')
        self.assertIn('invalid numeric value', str(context.exception))

    def test_parse_quantity_level_integer(self):
        """A level control accepts a bare integer"""
        self.assertEqual(grid.parse_quantity('4', 'level'), 4.0)

    def test_parse_quantity_level_rejects_unit(self):
        """A level control rejects any unit suffix"""
        with self.assertRaises(ValueError) as context:
            grid.parse_quantity('4GHz', 'level')
        self.assertIn('not allowed for a level control', str(context.exception))

    def test_parse_quantity_level_rejects_fraction(self):
        """A level control rejects a non-integer value"""
        with self.assertRaises(ValueError) as context:
            grid.parse_quantity('1.5', 'level')
        self.assertIn('must be an integer', str(context.exception))

    def test_parse_triple_full(self):
        """A full MIN:MAX:STEP triple parses all three fields"""
        result = grid.parse_triple('1.2GHz:3GHz:100MHz', 'frequency')
        self.assertEqual(result, {'min': 1.2e9, 'max': 3e9, 'step': 1e8})

    def test_parse_triple_bounds_only(self):
        """MIN:MAX sets only the bounds"""
        result = grid.parse_triple('1.2GHz:3GHz', 'frequency')
        self.assertEqual(result, {'min': 1.2e9, 'max': 3e9})

    def test_parse_triple_step_only(self):
        """::STEP sets only the step"""
        result = grid.parse_triple('::100MHz', 'frequency')
        self.assertEqual(result, {'step': 1e8})

    def test_parse_triple_min_only(self):
        """MIN:: sets only the minimum"""
        result = grid.parse_triple('1.2GHz::', 'frequency')
        self.assertEqual(result, {'min': 1.2e9})

    def test_parse_triple_max_only(self):
        """:MAX: sets only the maximum"""
        result = grid.parse_triple(':3GHz:', 'frequency')
        self.assertEqual(result, {'max': 3e9})

    def test_parse_triple_missing_separator(self):
        """A lone value with no ':' is ambiguous and rejected"""
        with self.assertRaises(ValueError) as context:
            grid.parse_triple('2GHz', 'frequency')
        self.assertIn('invalid range', str(context.exception))

    def test_parse_triple_too_many_fields(self):
        """More than three fields is rejected"""
        with self.assertRaises(ValueError):
            grid.parse_triple('1:2:3:4', 'frequency')

    def test_parse_triple_non_positive_step(self):
        """A zero or negative step is rejected"""
        with self.assertRaises(ValueError) as context:
            grid.parse_triple('1GHz:3GHz:0', 'frequency')
        self.assertIn('must be positive', str(context.exception))

    def test_parse_triple_min_exceeds_max(self):
        """A minimum greater than the maximum is rejected"""
        with self.assertRaises(ValueError) as context:
            grid.parse_triple('3GHz:1GHz', 'frequency')
        self.assertIn('min exceeds max', str(context.exception))

    def test_parse_sweep_dim_control_only(self):
        """A bare control resolves with no domain and no overrides"""
        self.assertEqual(
            grid.parse_sweep_dim('cpu-freq'),
            ('cpu_frequency', None, {}),
        )

    def test_parse_sweep_dim_with_domain(self):
        """An @DOMAIN clause is captured"""
        self.assertEqual(
            grid.parse_sweep_dim('cpu-freq@board'),
            ('cpu_frequency', 'board', {}),
        )

    def test_parse_sweep_dim_full(self):
        """A full CONTROL@DOMAIN=TRIPLE spec parses all parts"""
        self.assertEqual(
            grid.parse_sweep_dim('cpu-freq@board=1.2GHz:3GHz:100MHz'),
            ('cpu_frequency', 'board', {'min': 1.2e9, 'max': 3e9, 'step': 1e8}),
        )

    def test_parse_sweep_dim_canonical_name(self):
        """The canonical dashed control name is also accepted"""
        self.assertEqual(
            grid.parse_sweep_dim('cpu-frequency@package'),
            ('cpu_frequency', 'package', {}),
        )

    def test_parse_sweep_dim_all_aliases(self):
        """Every documented alias resolves to a control key"""
        expected = {
            'cpu-freq': 'cpu_frequency',
            'uncore-freq': 'cpu_uncore_frequency',
            'cpu-power': 'cpu_power',
            'gpu-freq': 'gpu_frequency',
            'gpu-power': 'gpu_power',
            'board-power': 'board_power',
            'prefetch': 'prefetch_disable',
        }
        for alias, control_key in expected.items():
            self.assertEqual(grid.parse_sweep_dim(alias)[0], control_key)

    def test_parse_sweep_dim_case_insensitive_control(self):
        """Control names are matched case-insensitively"""
        self.assertEqual(grid.parse_sweep_dim('CPU-Freq')[0], 'cpu_frequency')

    def test_parse_sweep_dim_prefetch_level_override(self):
        """A level control override parses as an integer with no units"""
        self.assertEqual(
            grid.parse_sweep_dim('prefetch=0:4:1'),
            ('prefetch_disable', None, {'min': 0.0, 'max': 4.0, 'step': 1.0}),
        )

    def test_parse_sweep_dim_unknown_control(self):
        """An unknown control names --list-controls in the error"""
        with self.assertRaises(ValueError) as context:
            grid.parse_sweep_dim('cpu-frq')
        self.assertIn("unknown control 'cpu-frq'", str(context.exception))
        self.assertIn('--list-controls', str(context.exception))

    def test_parse_sweep_dim_empty(self):
        """An empty spec is rejected"""
        with self.assertRaises(ValueError) as context:
            grid.parse_sweep_dim('   ')
        self.assertIn('empty --sweep specification', str(context.exception))

    def test_parse_sweep_dim_empty_domain(self):
        """An empty @DOMAIN clause is rejected"""
        with self.assertRaises(ValueError) as context:
            grid.parse_sweep_dim('cpu-freq@')
        self.assertIn('empty domain', str(context.exception))


if __name__ == '__main__':
    main()

