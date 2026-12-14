#!/usr/bin/env python3
#  Copyright (c) 2015 - 2026 Intel Corporation
#  SPDX-License-Identifier: BSD-3-Clause
#
import sys
import json
import logging
import os
import math
import re
from . import pio
from . import topo
from argparse import ArgumentParser
from typing import Optional, Union, List, Tuple

"""ControlGrid class for managing geopmwrite configurations."""

logger = logging.getLogger(__name__)

# Constants that are used to define the control grid
_DEFAULT_POWER_MAX = 6000
_DEFAULT_POWER_MIN = 200
_DEFAULT_POWER_STEP = 1
_PREFETCHER_CONTROL_SEQUENCE = (
    "MSR::MISC_FEATURE_CONTROL:DCU_HW_PREFETCHER_DISABLE",
    "MSR::MISC_FEATURE_CONTROL:L2_HW_PREFETCHER_DISABLE",
    "MSR::MISC_FEATURE_CONTROL:DCU_IP_PREFETCHER_DISABLE",
    "MSR::MISC_FEATURE_CONTROL:L2_ADJACENT_PREFETCHER_DISABLE",
)
# _MAX_PREFETCH_DISABLE_LEVEL represents the number of available prefetchers.
#  Selecting the max value disables all prefetchers.
_MAX_PREFETCH_DISABLE_LEVEL = len(_PREFETCHER_CONTROL_SEQUENCE)
# CPU_FREQUENCY_MAX_CONTROL only caps the frequency; other governors (e.g.
# powersave, schedutil) may still scale below the cap, so cpu_frequency
# sweeps force the "performance" governor to make the requested value stick.
_GOVERNOR_CONTROL = "CPU_FREQUENCY_GOVERNOR_CONTROL"
_GOVERNOR_PERFORMANCE = 0


class _PositiveSignal(str):
    """A signal name whose NaN or non-positive reading counts as unavailable.

    As a default range key that is not part of a tuple of fallbacks there is
    nothing to fall back to, so an unavailable reading is an error that says how
    to continue, see ControlGrid._get_range().  Such a default is read at every
    instance of the signal's domain and is the value that is valid on all of them.
    """


_CLI_FLAG_TO_CONTROL = {
    "cpu_frequency": (
        "CPU_FREQUENCY_MAX_CONTROL",
        "CPU_FREQUENCY_MIN_AVAIL",
        "CPU_FREQUENCY_STICKER", # Sticker (base) frequency, not the turbo max, is the default upper bound.
        "CPU_FREQUENCY_STEP",
    ),
    "cpu_uncore_frequency": (
        "CPU_UNCORE_FREQUENCY_MAX_CONTROL",
        # The uncore has its own minimum, which is not the core minimum, so there is no fallback.
        _PositiveSignal("UNCORE::INITIAL_MIN_FREQ_KHZ"),
        "CPU_UNCORE_FREQUENCY_MAX_CONTROL", # The current limit is read dynamically and used as the maximum value because it reflects the hardware's current configuration.
        "CPU_FREQUENCY_STEP",
    ),
    "cpu_power": (
        "POWERCAP::CPU_POWER_LIMIT",
        "CPU_POWER_MIN_AVAIL",
        "CPU_POWER_LIMIT_DEFAULT",
        _DEFAULT_POWER_STEP,
    ),
    "gpu_frequency": (
        "GPU_CORE_FREQUENCY_MAX_CONTROL",
        "GPU_CORE_FREQUENCY_MIN_AVAIL",
        "GPU_CORE_FREQUENCY_MAX_AVAIL",
        "GPU_CORE_FREQUENCY_STEP",
    ),
    "gpu_power": (
        "GPU_POWER_LIMIT_CONTROL",
        ("LEVELZERO::GPU_POWER_LIMIT_MIN_AVAIL", _DEFAULT_POWER_MIN),
        ("LEVELZERO::GPU_POWER_LIMIT_DEFAULT", "GPU_POWER_LIMIT_CONTROL"),
        _DEFAULT_POWER_STEP,
    ),
    "board_power": (
        "BOARD_POWER_LIMIT_CONTROL",
        _DEFAULT_POWER_MIN,
        _DEFAULT_POWER_MAX,
        _DEFAULT_POWER_STEP,
    ),
    "prefetch_disable": (
        "prefetch_disable",
        0,
        _MAX_PREFETCH_DISABLE_LEVEL,
        1,
    ),
}

# Mapping of user-facing --sweep control names (short aliases and the canonical
# dashed spellings) to the _CLI_FLAG_TO_CONTROL keys.
_CONTROL_ALIASES = {
    "cpu-freq": "cpu_frequency",
    "cpu-frequency": "cpu_frequency",
    "uncore-freq": "cpu_uncore_frequency",
    "cpu-uncore-frequency": "cpu_uncore_frequency",
    "cpu-power": "cpu_power",
    "gpu-freq": "gpu_frequency",
    "gpu-frequency": "gpu_frequency",
    "gpu-power": "gpu_power",
    "board-power": "board_power",
    "prefetch": "prefetch_disable",
    "prefetch-disable": "prefetch_disable",
}
# Category of each control, which selects the allowed unit suffixes.
_CONTROL_CATEGORY = {
    "cpu_frequency": "frequency",
    "cpu_uncore_frequency": "frequency",
    "cpu_power": "power",
    "gpu_frequency": "frequency",
    "gpu_power": "power",
    "board_power": "power",
    "prefetch_disable": "level",
}
# Unit suffix (lower-cased) to raw-unit multiplier for each category.
_UNIT_TABLE = {
    "frequency": {"hz": 1.0, "khz": 1e3, "mhz": 1e6, "ghz": 1e9},
    "power": {"w": 1.0, "kw": 1e3},
    "energy": {"j": 1.0, "kj": 1e3, "mj": 1e6},
    "time": {"s": 1.0, "ms": 1e-3, "us": 1e-6},
}
# Canonical unit spellings for each category, used in error messages.
_UNIT_CANONICAL = {
    "frequency": ("Hz", "kHz", "MHz", "GHz"),
    "power": ("W", "kW"),
    "energy": ("J", "kJ", "MJ"),
    "time": ("s", "ms", "us"),
}
# Preferred short alias for each canonical control key, used by --list-controls.
_PREFERRED_ALIAS = {
    "cpu_frequency": "cpu-freq",
    "cpu_uncore_frequency": "uncore-freq",
    "cpu_power": "cpu-power",
    "gpu_frequency": "gpu-freq",
    "gpu_power": "gpu-power",
    "board_power": "board-power",
    "prefetch_disable": "prefetch",
}
# Signals for the hardware minimum, maximum and native step that frequency
# sweeps are validated against, and whether a step off the native step is an
# error.  A GPU step is only the average spacing of the driver's clock list.
_FREQUENCY_HARDWARE_LIMITS = {
    "cpu_frequency": (
        "CPU_FREQUENCY_MIN_AVAIL",
        "CPU_FREQUENCY_MAX_AVAIL",
        "CPU_FREQUENCY_STEP",
        True,
    ),
    "cpu_uncore_frequency": (
        "UNCORE::INITIAL_MIN_FREQ_KHZ",
        "UNCORE::INITIAL_MAX_FREQ_KHZ",
        "CPU_FREQUENCY_STEP",
        True,
    ),
    "gpu_frequency": (
        "GPU_CORE_FREQUENCY_MIN_AVAIL",
        "GPU_CORE_FREQUENCY_MAX_AVAIL",
        "GPU_CORE_FREQUENCY_STEP",
        False,
    ),
}
# Largest distance, in native steps, from a whole number that still counts as one.
_STEP_TOLERANCE = 1e-6

# Matches a numeric value with an optional sign and alphabetic unit suffix.
_QUANTITY_RE = re.compile(
    r"^\s*([-+]?[0-9]*\.?[0-9]+(?:[eE][+-]?[0-9]+)?)\s*([A-Za-z]*)\s*$"
)


def split_quantity(text: str) -> Optional[Tuple[str, str]]:
    """Split a numeric token into its number and optional unit suffix.

    This is the public tokenizer shared by :func:`parse_quantity` and other
    modules (such as constraint parsing) that need to inspect a value's unit
    suffix without depending on the private matching regex.

    Args:
        text: A value token such as "2.8GHz", "250W", or "4".

    Returns:
        The ``(number, suffix)`` pair with a possibly empty suffix, or ``None``
        if the token is not a well-formed numeric quantity.
    """
    match = _QUANTITY_RE.match(text)
    if match is None:
        return None
    return match.group(1), match.group(2)


def parse_quantity(text: str, category: str) -> float:
    """Parse a numeric grid value with an optional unit suffix.

    Args:
        text: The value token, for example "2.8GHz", "250W", or "4".
        category: The value category that determines which unit suffixes are
            accepted: "frequency", "power", "energy", "time", or "level".

    Returns:
        float: The value converted to its raw unit (Hz for frequency, Watts
        for power, Joules for energy, seconds for time, and an integer level
        for "level").

    Raises:
        ValueError: If the token is malformed, negative, or carries an
            unrecognized or disallowed unit suffix.
    """
    parts = split_quantity(text)
    if parts is None:
        raise ValueError(f"invalid numeric value '{text}'")
    number, suffix = parts
    value = float(number)
    if value < 0:
        raise ValueError(f"value '{text}' must not be negative")
    if category == "level":
        if suffix:
            raise ValueError(
                f"unit '{suffix}' is not allowed for a level control"
            )
        if not value.is_integer():
            raise ValueError(f"level value '{text}' must be an integer")
        return value
    units = _UNIT_TABLE.get(category)
    if units is None:
        raise ValueError(f"no units defined for category '{category}'")
    if not suffix:
        return value
    multiplier = units.get(suffix.lower())
    if multiplier is None:
        canonical = ", ".join(_UNIT_CANONICAL[category])
        raise ValueError(
            f"unrecognized unit '{suffix}'; use one of {canonical}"
        )
    return value * multiplier


def parse_triple(text: str, category: str) -> dict:
    """Parse a MIN:MAX:STEP override triple using slice semantics.

    Any field may be omitted: "1.2GHz:3GHz" sets only the bounds, "::100MHz"
    sets only the step, and "1.2GHz::" sets only the minimum. At least one ':'
    separator must be present so a lone value is rejected as ambiguous.

    Args:
        text: The triple token following '=' in a --sweep specification.
        category: The control category used to parse each field's units.

    Returns:
        dict: A dictionary containing only the supplied 'min', 'max', and
        'step' keys mapped to their parsed float values.

    Raises:
        ValueError: If the triple has the wrong number of fields, a
            non-positive step, or a minimum that exceeds the maximum.
    """
    parts = text.split(":")
    if len(parts) < 2 or len(parts) > 3:
        raise ValueError(
            f"invalid range '{text}'; expected MIN:MAX[:STEP] with ':' separators"
        )
    overrides = {}
    for key, part in zip(("min", "max", "step"), parts):
        part = part.strip()
        if part:
            overrides[key] = parse_quantity(part, category)
    if "step" in overrides and overrides["step"] <= 0:
        raise ValueError(f"step in '{text}' must be positive")
    if "min" in overrides and "max" in overrides and overrides["min"] > overrides["max"]:
        raise ValueError(f"min exceeds max in '{text}'")
    return overrides


def parse_sweep_dim(spec: str) -> Tuple[str, Optional[str], dict]:
    """Parse a --sweep specification: CONTROL[@DOMAIN][=MIN:MAX:STEP].

    Args:
        spec: A single --sweep token, for example "cpu-freq",
            "cpu-freq@board", or "cpu-freq@board=1.2GHz:3GHz:100MHz".

    Returns:
        Tuple[str, Optional[str], dict]: The resolved _CLI_FLAG_TO_CONTROL
        key, the domain string (or None when '@DOMAIN' was omitted), and a
        dictionary of any 'min'/'max'/'step' overrides.

    Raises:
        ValueError: If the specification is empty, names an unknown control,
            or has an empty domain.
    """
    text = spec.strip()
    if not text:
        raise ValueError("empty --sweep specification")
    control_part = text
    triple = None
    if "=" in control_part:
        control_part, triple = control_part.split("=", 1)
    domain = None
    if "@" in control_part:
        control_part, domain = control_part.split("@", 1)
        domain = domain.strip()
        if not domain:
            raise ValueError(f"empty domain in --sweep '{spec}'")
    alias = control_part.strip()
    control_key = _CONTROL_ALIASES.get(alias.lower())
    if control_key is None:
        raise ValueError(f"unknown control '{alias}'; see --list-controls")
    overrides = {}
    if triple is not None:
        overrides = parse_triple(triple, _CONTROL_CATEGORY[control_key])
    return control_key, domain, overrides


# Human-readable unit label per category for the --list-controls table.
_CATEGORY_DISPLAY_UNIT = {
    "frequency": "Hz",
    "power": "W",
    "level": "level",
}


def native_domain(control_key: str) -> str:
    """Resolve the native domain name for a control.

    Args:
        control_key: A key from _CLI_FLAG_TO_CONTROL.

    Returns:
        str: The name of the domain on which the control natively applies,
        used when a --sweep specification omits an explicit '@DOMAIN'.
    """
    signal_key = _CLI_FLAG_TO_CONTROL[control_key][0]
    if control_key == "prefetch_disable":
        signal_key = _PREFETCHER_CONTROL_SEQUENCE[0]
    return topo.domain_name(pio.control_domain_type(signal_key))


def _format_range_value(getter) -> str:
    """Format a range value for display, substituting 'n/a' on failure.

    Args:
        getter: A zero-argument callable returning a numeric range value.

    Returns:
        str: The value formatted with '%g', or 'n/a' if the getter raised
        (for example when the underlying signal is unavailable).
    """
    try:
        return f"{getter():g}"
    except Exception:
        return "n/a"


def _is_whole(ratio: float) -> bool:
    """Return whether a ratio is a whole number, within rounding error."""
    return math.isclose(ratio, round(ratio), rel_tol=1e-9, abs_tol=1e-12)


def add_grid_cli_arguments(parser: ArgumentParser) -> None:
    """Register the compact sweep and discovery arguments on a parser."""
    parser.add_argument(
        "--sweep",
        action="append",
        default=None,
        metavar="DIM",
        dest="sweep",
        help="Add a control dimension to sweep (repeatable). "
             "DIM = CONTROL[@DOMAIN][=MIN:MAX:STEP]. Domain defaults to the "
             "control's native domain and bounds default to auto-detected "
             "values. For cpu-freq the default maximum is the sticker (base) "
             "frequency, not the turbo max, and a performance-governor control "
             "is added to the generated configuration. Frequency ranges must "
             "lie within the hardware range and on its step; otherwise the "
             "hardware limits and a valid alternative are reported. See "
             "--list-controls for names, domains, and units.",
    )
    parser.add_argument(
        "--list-controls",
        action="store_true",
        default=False,
        dest="list_controls",
        help="Print available control names, native domain, units, and "
             "detected min/max/step, then exit.",
    )

def prefetch_settings(level: int) -> List[Tuple[str, int]]:
    """Derive MSR disable values for a prefetch optimization level.

    Args:
        level: Desired prefetch disable level produced by the grid. Higher
            values disable deeper layers of hardware prefetchers.

    Returns:
        List[Tuple[str, int]]: Ordered pairs mapping each prefetch MSR control
        name to the disable value that should be written.
    """
    settings: List[Tuple[str, int]] = []
    for idx, control_name in enumerate(_PREFETCHER_CONTROL_SEQUENCE):
        disable = 1 if level > idx else 0
        settings.append((control_name, disable))
    return settings

def _format_frequency(hertz: float, separator: str = " ") -> str:
    """Render a frequency in the largest unit that keeps the number at or above 1."""
    for suffix, scale in (("GHz", 1e9), ("MHz", 1e6), ("kHz", 1e3)):
        if hertz >= scale:
            return f"{hertz / scale:.10g}{separator}{suffix}"
    return f"{hertz:.10g}{separator}Hz"

def _sweep_token(hertz: float) -> str:
    """Render a frequency for a --sweep argument, in Hz if a unit would lose precision."""
    token = _format_frequency(hertz, "")
    if math.isfinite(hertz) and math.isclose(parse_quantity(token, "frequency"), hertz, rel_tol=1e-13):
        return token
    return repr(hertz)

def _is_whole_step(value: float) -> bool:
    return abs(value - round(value)) <= _STEP_TOLERANCE

def _floor_count(count: float) -> int:
    """Whole steps in count, where a count within the divisibility tolerance of a whole number is that number."""
    nearest = round(count)
    if math.isclose(count, nearest, rel_tol=1e-9, abs_tol=1e-12):
        return nearest
    return math.floor(count)

def _neighbouring_steps(value: float, anchor: float, native: float,
                        hw_min: Optional[float], hw_max: Optional[float]) -> List[float]:
    """Return the steps on either side of an off-grid value that lie in the hardware range."""
    position = (value - anchor) / native
    candidates = (anchor + math.floor(position) * native,
                  anchor + math.ceil(position) * native)
    return [step for step in candidates
            if step > 0
            and (hw_min is None or step >= hw_min)
            and (hw_max is None or step <= hw_max)]

def _closest_valid_range(minimum: float, maximum: float, step: float,
                         hw_min: Optional[float], hw_max: Optional[float],
                         native: Optional[float], anchor: float) -> Optional[Tuple[float, float, float]]:
    """Find the largest valid (min, max, step) inside the requested range.

    The minimum is rounded up and the maximum and step are rounded down, so the
    result never reaches beyond what was requested or beyond the hardware range.
    Without a native step only the hardware range and the divisibility of the
    span are enforced.

    Returns:
        The (min, max, step) triple, or None if no grid point lies inside both
        the requested and the hardware range.
    """
    low = minimum if hw_min is None else max(minimum, hw_min)
    high = maximum if hw_max is None else min(maximum, hw_max)
    if native is None:
        first, last, new_step = low, high, step
    else:
        first = max(anchor + math.ceil((low - anchor) / native - _STEP_TOLERANCE) * native, native)
        last = anchor + math.floor((high - anchor) / native + _STEP_TOLERANCE) * native
        # A range of one value may have a NaN step
        new_step = max(math.floor(step / native + _STEP_TOLERANCE), 1) * native if math.isfinite(step) else step
    if first > last:
        return None
    span = last - first
    if span > 0:
        new_step = min(new_step, span)
        last = first + _floor_count(span / new_step) * new_step
    return first, last, new_step

def _read_instance(signal: str, domain_type: int, idx: int) -> float:
    """Read one instance of a hardware limit, which must be a positive number."""
    value = pio.read_signal(signal, domain_type, idx)
    if not (math.isfinite(value) and value > 0):
        raise RuntimeError(f"{signal} reads {value}, which is not a usable limit")
    return value

def _read_instances(signal: str) -> List[float]:
    """Read a hardware limit at every instance of its own domain.

    Raises:
        RuntimeError: If the signal cannot be read at an instance, or reads NaN or a value that
            is not positive there.
    """
    domain_type = pio.signal_domain_type(signal)
    count = topo.num_domain(domain_type)
    if count == 0:
        raise RuntimeError(f"{signal} has no instances")
    return [_read_instance(signal, domain_type, idx) for idx in range(count)]

class ControlGrid:
    """
    ControlGrid class to manage control grid configurations.

    This class allows users to define a grid of control parameters for
    geopmwrite configurations. It supports various control types and
    domains, and can generate configurations based on specified
    coordinates within the grid.
    """
    def __init__(self, argv: Optional[List[str]] = None):
        """Initialize the ControlGrid with command line arguments.

        Args:
            argv (list[str], optional): List of command line arguments.
            If None, uses sys.argv[1:] by default.
        """
        if argv is None:
            argv = sys.argv[1:]
        self.control_name = []
        self.domain_type = []
        self.domain_idx = []
        self.coordinate = None
        self.coordinate_range = False
        self.list_controls = False
        self.parser = self._create_parser()
        self.do_write = False

        args = self.parser.parse_args(argv)
        self.range_overrides = {}

        if args.list_controls:
            self.list_controls = True
            self.grid_data = []
            return

        # Build each requested dimension from its --sweep specification.
        for spec in (args.sweep or []):
            control_key, domain, overrides = parse_sweep_dim(spec)
            if domain is None:
                domain = native_domain(control_key)
            self.add_dimension(control_key, domain)
            if overrides:
                self.range_overrides.setdefault(control_key, {}).update(overrides)

        self.grid_data = self._get_grid_data()
        if args.coordinate is not None:
            self.coordinate = args.coordinate
        elif args.coordinate_file is not None:
            with open(args.coordinate_file) as fid:
                content = fid.read()
                self.coordinate = [int(tok) for tok in content.split()]
        elif args.coordinate_range:
            self.coordinate_range = True
        if args.write:
            if self.coordinate is None:
                raise ValueError('Either --coordinate or --coordinate-file must also be provided when using --write option')
            self.do_write = True

    def _create_parser(self) -> ArgumentParser:
        """Create the argument parser for ControlGrid.
        Returns:
            ArgumentParser: Configured argument parser.
        """
        parser = ArgumentParser(description="Define an N dimensional control grid")
        add_grid_cli_arguments(parser)
        grp = parser.add_mutually_exclusive_group()
        grp.add_argument(
            "--coordinate",
            nargs="+",
            type=int,
            help="Generate a geopmwrite configuration for a grid point",
        )
        grp.add_argument(
            "--coordinate-file",
            default=None,
            help="Generate a geopmwrite configuration for a grid point stored in file",
        )
        grp.add_argument(
            "--coordinate-range",
            action="store_true",
            default=False,
            help="Print the size of each dimension of the grid"
        )
        parser.add_argument(
            "--write",
            action="store_true",
            help="Write configuration to the platform"
        )
        return parser

    def add_dimension(self, control_name: str, domain: Union[int, str]) -> int:
        """Add a dimension to the control grid.

        Args:
            control_name (str): Name of the control to add.
            domain (int or str): Domain type or name where the control applies.
        Returns:
            int: Index of the added dimension.
        """
        domain = topo.domain_name(domain)
        num_domain = topo.num_domain(domain)
        control_key = _CLI_FLAG_TO_CONTROL[control_name][0]
        if control_name == "prefetch_disable":
            control_key = _PREFETCHER_CONTROL_SEQUENCE[0]
        native_domain = pio.control_domain_type(control_key)
        try:
            topo.domain_nested(native_domain, domain, 0)
        except RuntimeError:
            raise ValueError(f"Control {control_name} cannot be applied to domain {domain}.")
        if control_name not in _CLI_FLAG_TO_CONTROL:
            raise ValueError(f"Control {control_name} is not recognized.")
        for domain_idx in range(num_domain):
            self.control_name.append(control_name)
            self.domain_type.append(domain)
            self.domain_idx.append(domain_idx)
        return len(self.control_name) - 1

    def get_minimum(self, control_name: str, domain: str) -> float:
        """Get the minimum value for a control parameter.
        Args:
            control_name (str): Name of the control to query.
            domain (str): Name of domain where the control applies.
        Returns:
            float: Minimum value for the specified control.
        """
        return self._get_range(control_name, domain, 1)

    def get_maximum(self, control_name: str, domain: str) -> float:
        """Get the maximum value for a control parameter.
        Args:
            control_name (str): Name of the control to query.
            domain (str): Name of domain where the control applies.
        Returns:
            float: Maximum value for the specified control.
        """
        return self._get_range(control_name, domain, 2)

    def get_step(self, control_name: str) -> float:
        """Get the step size for a control parameter.
        Args:
            control_name (str): Name of the control to query.
        Returns:
            float: Step size for the specified control.
        """
        return self._get_range(control_name, 'board', 3)

    def _get_range(self, control_name: str, domain: str, index: int) -> float:
        """Get a specific range value for a control parameter.
        Args:
            control_name (str): Name of the control to query.
            domain (str): Name of domain where the control applies.
            index (int): Index of the range value to retrieve (1: min, 2: max, 3: step).
        Returns:
            float: The requested range value for the specified control. An
                   automatic power bound is rounded inward if the step cannot
                   span the range.
        Raises:
            RuntimeError: If the value cannot be read.  A default that is a lone
                _PositiveSignal has no fallback, so the error names the signal and
                the --sweep that avoids it.
        """
        if control_name not in _CLI_FLAG_TO_CONTROL:
            raise ValueError(f"Control {control_name} is not recognized.")
        override = self.range_overrides.get(control_name, {})
        if index == 1 and 'min' in override:
            return override['min']
        if index == 2 and 'max' in override:
            return override['max']
        if index == 3 and 'step' in override:
            return override['step']
        key = _CLI_FLAG_TO_CONTROL[control_name][index]
        try:
            if isinstance(key, _PositiveSignal):
                # The value that is valid on every instance: the highest minimum or lowest maximum
                readings = _read_instances(key)
                return max(readings) if index == 1 else min(readings)
            value = self._resolve_range_value(key, domain)
        except RuntimeError as err:
            if not isinstance(key, _PositiveSignal):
                raise
            alias = _PREFERRED_ALIAS[control_name]
            name = ("minimum", "maximum", "step")[index - 1]
            raise RuntimeError(
                f"{alias}: the default {name} {key} is not usable\n"
                f"  cause: {err}\n"
                f"  The installed libgeopmd may not provide this signal, or the access list "
                f"may not grant it; check with: geopmread {key} {domain} 0\n"
                f"  To sweep anyway, give the {name} explicitly: "
                f"--sweep {alias}@{domain}=MIN:MAX[:STEP]") from err
        if index in (1, 2) and _CONTROL_CATEGORY[control_name] == "power":
            value = self._align_power_bound(control_name, domain, index, value)
        return value

    def _align_power_bound(self, control_name: str, domain: str, index: int, value: float) -> float:
        """Round an automatic power bound inward if the step cannot span the range.

        The bound moves to a whole number of steps from the opposite bound,
        which stays where it is. With two automatic bounds the maximum stays
        and the minimum moves. For cpu_power the maximum is the TDP, and half
        of an odd-watt TDP is a fractional minimum that a 1 W step cannot
        reach from it. A range that the step already spans is left as it is.
        Args:
            control_name (str): Name of the power control.
            domain (str): Name of domain where the control applies.
            index (int): Index of the bound (1: min, 2: max).
            value (float): The detected value of the bound.
        Returns:
            float: The bound, rounded inward if the step cannot span the range.
        Raises:
            ValueError: If the step is larger than the range.
        """
        override = self.range_overrides.get(control_name, {})
        # The maximum anchors the steps unless --sweep gave a minimum
        if index == 2 and 'min' not in override:
            return value
        opposite_field, opposite_index = ('max', 2) if index == 1 else ('min', 1)
        opposite = override.get(opposite_field)
        if opposite is None:
            try:
                opposite = self._resolve_range_value(
                    _CLI_FLAG_TO_CONTROL[control_name][opposite_index], domain)
            except RuntimeError:
                # Without the maximum there is no range to align
                return value
        step = self._get_range(control_name, domain, 3)
        steps = ((opposite - value) if index == 1 else (value - opposite)) / step
        if not math.isfinite(steps) or steps < 0 or _is_whole(steps):
            return value
        whole = math.floor(steps)
        if whole == 0:
            low, high = (value, opposite) if index == 1 else (opposite, value)
            raise ValueError(f"Grid for {control_name} has a step of {step:g} W, "
                             f"which is larger than the range from {low:g} W to {high:g} W.")
        return float(opposite - whole * step if index == 1 else opposite + whole * step)

    def _resolve_range_value(self, key, domain: Union[int, str]) -> float:
        """
        Resolve a range value for a control parameter, supporting multiple fallback mechanisms.

        Args:
            key (Union[str, int, float, tuple]): The identifier for the range value. This can be:
                - A string: The name of a signal to read via pio.read_signal.
                - An int or float: The value is returned directly.
                - A tuple: A sequence of fallback keys. Each candidate is tried in order until one succeeds.
                  If all candidates fail (raise RuntimeError), the last error is raised.
            domain (Union[int, str]): The domain identifier or type to use when reading a signal.

        Returns:
            float: The resolved range value for the control parameter.

        Fallback behavior for tuple-type keys:
            If `key` is a tuple, each element is treated as a candidate key. The method recursively attempts
            to resolve each candidate in order. The first candidate that does not raise a RuntimeError is used,
            and its value is returned. If all candidates fail, the last RuntimeError is raised. If the tuple is empty,
            a ValueError is raised. A _PositiveSignal candidate also fails if it reads NaN or a value that is not
            positive.

        Raises:
            RuntimeError: If all tuple candidates fail with a RuntimeError.
            ValueError: If no valid value is found for a tuple key.
            TypeError: If the key is of an unsupported type.
        """
        return self._resolve_range(key, domain)[0]

    def _resolve_range(self, key, domain: Union[int, str]) -> Tuple[float, str]:
        """Resolve a range value like _resolve_range_value() and name where it came from.

        Returns:
            Tuple[float, str]: The value and the signal it was read from, or "default"
            for a constant.
        """
        if isinstance(key, tuple):
            last_error = None
            for candidate in key:
                try:
                    return self._resolve_range(candidate, domain)
                except RuntimeError as err:
                    last_error = err
                    continue
            if last_error is not None:
                raise last_error
            raise ValueError("No valid value found for range tuple")
        if isinstance(key, (int, float)):
            return key, "default"
        if isinstance(key, str):
            try:
                value = pio.read_signal(key, domain, 0)
            except RuntimeError:
                value = pio.read_signal(key, 0, 0)
            if isinstance(key, _PositiveSignal) and not (math.isfinite(value) and value > 0):
                raise RuntimeError(f"{key} reads {value}, which is not a usable limit")
            return value, str(key)
        raise TypeError(f"Unsupported range key type: {type(key)}")

    def _range_source(self, control_name: str, index: int, domain: str) -> str:
        """Name where a range value comes from: "--sweep" or the signal it is read from."""
        if ('min', 'max', 'step')[index - 1] in self.range_overrides.get(control_name, {}):
            return "--sweep"
        # The step is read at the board domain, see get_step()
        return self._resolve_range(_CLI_FLAG_TO_CONTROL[control_name][index],
                                   'board' if index == 3 else domain)[1]

    @staticmethod
    def _read_limits(signal: str) -> Tuple[List[float], int]:
        """Read a hardware limit at every instance of its own domain.

        Returns:
            The usable readings and the number of instances.  An instance that cannot
            be read, or reads NaN or a value that is not positive, has no reading.
        """
        try:
            domain_type = pio.signal_domain_type(signal)
            count = topo.num_domain(domain_type)
        except RuntimeError:
            return [], 0
        readings = []
        for idx in range(count):
            try:
                readings.append(_read_instance(signal, domain_type, idx))
            except RuntimeError:
                pass
        return readings, count

    def _check_defaults(self, control: str, domain: str, minimum: float,
                        maximum: float, step: float) -> None:
        """Raise RuntimeError if a default range value of a frequency control is unusable.

        A default that is NaN or not positive, as when GPUs that differ are read
        at the board domain, would otherwise become a bad grid value or an
        arithmetic error.  A range of one value has no default step to check.
        """
        single = math.isclose(maximum - minimum, 0.0, rel_tol=1e-9, abs_tol=1e-12)
        for index, name, value in ((1, "minimum", minimum), (2, "maximum", maximum), (3, "step", step)):
            if (math.isfinite(value) and value > 0) or (index == 3 and single):
                continue
            source = self._range_source(control, index, domain)
            if source == "--sweep":
                continue
            alias = _PREFERRED_ALIAS[control]
            raise RuntimeError(
                f"{alias}: the default {name} {source} reads {value}, which is not usable\n"
                f"  To sweep anyway, give the {name} explicitly: "
                f"--sweep {alias}@{domain}=MIN:MAX[:STEP]")

    def get_dimensions(self) -> List[tuple]:
        """Get the dimensions of the control grid.
        Returns:
            list[tuple]: A list of tuples containing control name, domain type, and domain index"""
        return zip(self.control_name, self.domain_type, self.domain_idx)

    def get_dimension_grid(self, dimension_idx: int) -> List[float]:
        """Get the grid values for a specific dimension.

        The range of a frequency dimension is also validated against the
        hardware, see _get_frequency_grid().

        Args:
            dimension_idx (int): Index of the dimension to retrieve.
        Returns:
            list[float]: List of grid values for the specified dimension.
        Raises:
            ValueError: If the range is not a valid grid for the control.
            RuntimeError: If a default range value of a frequency control is NaN or not positive.
        """
        control = self.control_name[dimension_idx]
        domain = self.domain_type[dimension_idx]
        minimum = self.get_minimum(control, domain)
        maximum = self.get_maximum(control, domain)
        # A range of one value needs no step, so its default is not read
        if (math.isclose(maximum - minimum, 0.0, rel_tol=1e-9, abs_tol=1e-12)
                and 'step' not in self.range_overrides.get(control, {})):
            step = math.nan
        else:
            step = self.get_step(control)
        if control in _FREQUENCY_HARDWARE_LIMITS:
            self._check_defaults(control, domain, minimum, maximum, step)
        if step <= 0:
            raise ValueError(f"Grid for {control} has a non-positive step size.")
        if maximum < minimum:
            raise ValueError(f"Grid for {control} has maximum less than minimum.")
        if control in _FREQUENCY_HARDWARE_LIMITS:
            return self._get_frequency_grid(control, domain, minimum, maximum, step)
        span = maximum - minimum
        if math.isclose(span, 0.0, rel_tol=1e-9, abs_tol=1e-12):
            # Zero-span: return a single value grid
            return [minimum]
        steps_float = span / step
        steps_int = int(round(steps_float))
        if not _is_whole(steps_float):
            raise ValueError(f"Grid for {control} is not evenly divisible by step size.")
        num_step = steps_int + 1
        if num_step <= 0:
            raise ValueError(f"Grid for {control} has no steps.")
        return [minimum + idx * step for idx in range(num_step)]

    # Frequency sweeps are validated against the hardware (issue #4087).  An
    # "error" stops the run before anything is written; a "warning" only logs.
    # A hardware limit that is unreadable, 0 or NaN is treated as unknown.
    # Each hardware limit is read at every instance of its signal's domain and the
    # range common to all of them is used: the highest minimum and the lowest
    # maximum.  An instance that cannot be read is left out with a warning.  For
    # cpu-freq and uncore-freq the minima must be a whole number of native steps
    # apart, so that one step grid is valid on every instance.  A default minimum,
    # maximum or step that is NaN or not positive is an error, except the step of
    # a range of one value.
    #
    # |                                          | cpu-freq                    | uncore-freq                                                      | gpu-freq                         |
    # |------------------------------------------|-----------------------------|------------------------------------------------------------------|----------------------------------|
    # | Hardware range from                      | CPU_FREQUENCY_MIN/MAX_AVAIL | UNCORE::INITIAL_MIN/MAX_FREQ_KHZ when readable                   | GPU_CORE_FREQUENCY_MIN/MAX_AVAIL |
    # | Default min, if not in --sweep           | CPU_FREQUENCY_MIN_AVAIL     | UNCORE::INITIAL_MIN_FREQ_KHZ; error if unknown, no fallback      | GPU_CORE_FREQUENCY_MIN_AVAIL     |
    # | 1. Step is a multiple of the native step | error                       | error                                                            | warning                          |
    # | 2. Min and max within hardware range     | error                       | error; if the range can't be read, skip with a warning           | error                            |
    # | 3. Min on the hardware step              | error                       | error; if the range can't be read, require a multiple of 100 MHz | warning                          |
    # | 4. Max - min divides evenly by the step  | error (as today)            | error                                                            | error                            |
    # | Output values rounded to exact steps     | yes                         | yes                                                              | no                               |
    def _get_frequency_grid(self, control: str, domain: str, minimum: float,
                            maximum: float, step: float) -> List[float]:
        """Validate a frequency sweep against the hardware and build its grid.

        Args:
            control (str): A key of _FREQUENCY_HARDWARE_LIMITS.
            domain (str): Name of the domain where the control applies.
            minimum (float): Minimum of the sweep in Hz.
            maximum (float): Maximum of the sweep in Hz.
            step (float): Step of the sweep in Hz.
        Returns:
            list[float]: The grid values.  Controls that enforce the native step
            get whole multiples of it, so the values carry no rounding error.
        Raises:
            ValueError: If the sweep cannot be applied exactly.  The message lists
                every failed check, the hardware limits, and a valid alternative.
        """
        alias = _PREFERRED_ALIAS[control]
        min_signal, max_signal, step_signal, enforce_step = _FREQUENCY_HARDWARE_LIMITS[control]
        fmt = _format_frequency
        (mins, min_count), (maxs, max_count), (steps, step_count) = (
            self._read_limits(signal) for signal in (min_signal, max_signal, step_signal))
        # The range common to every instance is valid on all of them
        hw_min = max(mins) if mins else None
        hw_max = min(maxs) if maxs else None
        native = max(steps) if steps else None
        unknown = [f"{name} ({signal})" for name, limit, signal in
                   (("minimum", hw_min, min_signal), ("maximum", hw_max, max_signal),
                    ("step", native, step_signal)) if limit is None]
        if unknown:
            logger.warning(f"{alias}: not checking against hardware limits that are unreadable "
                           f"or 0: {', '.join(unknown)}")
        partial = [f"{signal} ({count - len(readings)} of {count} instances)"
                   for signal, readings, count in ((min_signal, mins, min_count),
                                                   (max_signal, maxs, max_count),
                                                   (step_signal, steps, step_count))
                   if readings and len(readings) < count]
        if partial:
            logger.warning(f"{alias}: checking against the readable instances only; "
                           f"unreadable or 0 at {', '.join(partial)}")
        if enforce_step and mins and native is not None:
            if any(not _is_whole_step((hw_min - value) / native) for value in mins):
                raise ValueError(
                    f"{alias}: no value is on the hardware step grid of every instance, because "
                    f"{min_signal} reads {', '.join(fmt(value) for value in sorted(set(mins)))}, "
                    f"which are not a whole number of native steps ({fmt(native)}) apart")
        # Without a hardware minimum the step grid starts at 0
        anchor = hw_min if hw_min is not None else 0.0

        def named(label: str, value: float, index: int) -> str:
            source = self._range_source(control, index, domain)
            origin = "" if source == "--sweep" else f" (auto-detected from {source})"
            return f"{label} {fmt(value)}{origin}"

        def limit_source(signal: str, readings: Optional[List[float]], pick: str) -> str:
            distinct = sorted(set(readings or ()))
            if len(distinct) < 2:
                return signal
            return f"{signal}, {pick} of {', '.join(fmt(value) for value in distinct)}"

        values = ((1, "min", minimum), (2, "max", maximum))
        failures = []  # (is_error, text), in the order of the checks
        # A range of one value may have a NaN step, which has nothing to check
        if native is not None and math.isfinite(step) and (
                not _is_whole_step(step / native) or round(step / native) < 1):
            failures.append((enforce_step, f"{named('step', step, 3)} is not a multiple of "
                                           f"the native step {fmt(native)}"))
        out_of_range = set()
        for index, label, value in values:
            if hw_min is not None and value < hw_min and not math.isclose(value, hw_min, rel_tol=1e-9):
                failures.append((True, f"{named(label, value, index)} is below the hardware "
                                       f"minimum {fmt(hw_min)}"))
                out_of_range.add(label)
            elif hw_max is not None and value > hw_max and not math.isclose(value, hw_max, rel_tol=1e-9):
                failures.append((True, f"{named(label, value, index)} is above the hardware "
                                       f"maximum {fmt(hw_max)}"))
                out_of_range.add(label)
        if native is not None:
            for index, label, value in values:
                if label in out_of_range or _is_whole_step((value - anchor) / native):
                    continue
                near = [fmt(neighbour) for neighbour in
                        _neighbouring_steps(value, anchor, native, hw_min, hw_max)]
                hint = ""
                if len(near) == 2:
                    hint = f"; the nearest valid values are {near[0]} and {near[1]}"
                elif near:
                    hint = f"; the nearest valid value is {near[0]}"
                failures.append((enforce_step, f"{named(label, value, index)} is not on the "
                                               f"hardware step grid{hint}"))
        span = maximum - minimum
        count = 0
        if not math.isclose(span, 0.0, rel_tol=1e-9, abs_tol=1e-12):
            count = int(round(span / step))
            if not math.isclose(span / step, count, rel_tol=1e-9, abs_tol=1e-12):
                failures.append((True, f"max - min ({fmt(span)}) is not evenly divisible by "
                                       f"step size {fmt(step)}"))
        if failures:
            self._report_frequency_failures(
                alias, domain, (minimum, maximum, step), failures,
                ((hw_min, limit_source(min_signal, mins, "highest")),
                 (hw_max, limit_source(max_signal, maxs, "lowest")),
                 (native, limit_source(step_signal, steps, "highest"))),
                native if enforce_step else None, anchor)
        if enforce_step and native is not None:
            first = round((minimum - anchor) / native)
            if count == 0:
                return [anchor + first * native]
            stride = round(step / native)
            return [anchor + (first + idx * stride) * native for idx in range(count + 1)]
        # A GPU with a single clock reports a NaN step, which no value may be multiplied by
        return [minimum] if count == 0 else [minimum + idx * step for idx in range(count + 1)]

    @staticmethod
    def _report_frequency_failures(alias: str, domain: str, request: Tuple[float, float, float],
                                   failures: List[Tuple[bool, str]],
                                   limits: Tuple[Tuple[Optional[float], str], ...],
                                   native: Optional[float], anchor: float) -> None:
        """Raise ValueError if any failure is an error, otherwise log them as a warning.

        Args:
            alias (str): The --sweep name of the control.
            domain (str): Name of the domain where the control applies.
            request (tuple): The requested (min, max, step) in Hz.
            failures (list): (is_error, text) pairs describing each failed check.
            limits (tuple): (value, signal) pairs for the hardware min, max and step.
            native (float): Native step used to build a valid alternative, or None
                if the step is not enforced or not known.
            anchor (float): Frequency where the native step grid starts.
        """
        def sweep(triple: Tuple[float, float, float]) -> str:
            shown = triple if math.isfinite(triple[2]) else triple[:2]  # No step for a range of one value
            return f"--sweep {alias}@{domain}=" + ":".join(_sweep_token(value) for value in shown)

        hardware = ", ".join(
            f"{label} {_format_frequency(value) if value is not None else 'unknown'} ({signal})"
            for label, (value, signal) in zip(("min", "max", "step"), limits))
        lines = [f"  {text}" for _, text in failures] + [f"  hardware: {hardware}"]
        if not any(is_error for is_error, _ in failures):
            logger.warning("\n".join([f"{sweep(request)} may not match the hardware steps:"] + lines))
            return
        closest = _closest_valid_range(*request, limits[0][0], limits[1][0], native, anchor)
        if closest is not None:
            single = closest[0] == closest[1]
            lines.append(f"  closest valid: {sweep(closest)}"
                         + (" (single-point grid; geopmopt needs a wider range to optimize)" if single else ""))
        raise ValueError("\n".join([f"{sweep(request)} cannot be applied exactly:"] + lines))

    def _get_grid_data(self) -> List[dict]:
        """Get the grid data for all dimensions.
        Returns:
            list[dict]: A list of dictionaries containing control, domain type, domain index, and
                        settings for each dimension.
        """
        grids = {}
        grid_data = []
        for idx, (control, domain_type, domain_idx) in enumerate(self.get_dimensions()):
            # Every instance of a control in a domain has the same grid; build it
            # once so a frequency sweep is validated and warned about once.  A
            # frequency grid is checked against the range common to all instances.
            if (control, domain_type) not in grids:
                grids[(control, domain_type)] = self.get_dimension_grid(idx)
            grid_data.append({
                "control": _CLI_FLAG_TO_CONTROL[control][0],
                "domain": domain_type,
                "domain_idx": domain_idx,
                "settings": list(grids[(control, domain_type)])
            })
        return grid_data

    def get_grid_data(self) -> List[dict]:
        return self.grid_data

    def get_json(self) -> str:
        """Get the grid data in JSON format.
        Returns:
            str: JSON string representation of the grid data.
        """
        grid_data = self.get_grid_data()
        return json.dumps(grid_data, indent=4)

    def list_controls_str(self) -> str:
        """Render the catalog of available controls as a fixed-width table.

        For each control the table lists its preferred --sweep alias, native
        domain, display units, and the auto-detected minimum, maximum, and step.
        Values that cannot be resolved (for example an unavailable signal) are
        shown as 'n/a' so a single missing control does not abort the listing.

        Returns:
            str: A multi-line, fixed-width table suitable for printing.
        """
        header = (f"{'CONTROL':<14}{'DOMAIN':<10}{'UNITS':<8}"
                  f"{'MIN':<14}{'MAX':<14}{'STEP':<14}")
        lines = [header]
        for control_key in _CLI_FLAG_TO_CONTROL:
            alias = _PREFERRED_ALIAS[control_key]
            units = _CATEGORY_DISPLAY_UNIT[_CONTROL_CATEGORY[control_key]]
            try:
                domain = native_domain(control_key)
            except Exception:
                domain = "n/a"
            minimum = _format_range_value(
                lambda ck=control_key, dm=domain: self.get_minimum(ck, dm))
            maximum = _format_range_value(
                lambda ck=control_key, dm=domain: self.get_maximum(ck, dm))
            step = _format_range_value(
                lambda ck=control_key: self.get_step(ck))
            lines.append(f"{alias:<14}{domain:<10}{units:<8}"
                         f"{minimum:<14}{maximum:<14}{step:<14}")
        return "\n".join(lines)

    def run(self) -> str:
        """Get the standard output for the command line tool.
        Returns:
            str: Output suitable for the command line arguments provided.
        """
        if self.list_controls:
            return self.list_controls_str()
        if self.coordinate_range:
            return ' '.join([str(len(dim["settings"])) for dim in self.get_grid_data()])
        elif self.coordinate is None:
            return self.get_json()
        elif self.do_write:
            self.write_config()
            return ""
        else:
            return self.get_config_str()

    def get_config(self, coordinate: Optional[List[int]] = None) -> List[tuple]:
        """Get the configuration for the specified coordinate.

        If coordinate is None, it uses the instance's coordinate.
        If the coordinate is not provided or does not match the grid dimensions,
        it raises a ValueError.

        When the grid includes a ``cpu_frequency`` dimension, a
        ``CPU_FREQUENCY_GOVERNOR_CONTROL board 0 0`` tuple is prepended to the
        result so that the requested frequency is honored under the
        ``performance`` governor rather than treated only as a cap under another
        governor.
        Args:
            coordinate (list[int], optional): List of indices for each control dimension.
        Returns:
            list[tuple]: A list of tuples containing control name, domain type, domain index,
                         and settings for each dimension.
        """
        if coordinate is None:
            coordinate = self.coordinate
        if len(self.control_name) == 0:
            raise RuntimeError(f"Called get_config(), but ControlGrid has not been configured")
        if coordinate is None or len(coordinate) != len(self.control_name):
            raise ValueError(f"Input coordinate not correctly sized, must be length {len(self.control_name)}")
        result = []
        for idx, dim in enumerate(self.get_grid_data()):
            value = dim["settings"][coordinate[idx]]
            if dim["control"] == "prefetch_disable":
                level = int(round(value))
                level = max(0, min(_MAX_PREFETCH_DISABLE_LEVEL, level))
                for control_name, setting in prefetch_settings(level):
                    result.append((control_name, dim["domain"], dim["domain_idx"], setting))
                continue
            result.append((dim["control"], dim["domain"], dim["domain_idx"], value))
            min_control = dim["control"].replace("_MAX_", "_MIN_")
            if min_control != dim["control"] and min_control in pio.control_names() and min_control != "CPU_FREQUENCY_MIN_CONTROL":
                result.append((min_control, dim["domain"], dim["domain_idx"], value))
        if "cpu_frequency" in self.control_name:
            result.insert(0, (_GOVERNOR_CONTROL, "board", 0, _GOVERNOR_PERFORMANCE))
        return result

    def get_config_str(self, coordinate: Optional[List[int]] = None):
        """Get the geopmwrite configuration string for the specified coordinate.

        If coordinate is None, it uses the instance's coordinate.
        Args:
            coordinate (list[int], optional): List of indices for each control dimension.
        Returns:
            str: A string representation of the configuration commands to configure geopmwrite.
        """
        config = self.get_config(coordinate)
        result = []
        for cmd in config:
            cmd = [str(cc) for cc in cmd]
            result.append(' '.join(cmd))
        return '\n'.join(result)

    def write_config(self, coordinate=None):
        config = self.get_config(coordinate)
        handles = []
        for cmd in config:
            handles.append(pio.push_control(*cmd[:3]))
        for idx, control in enumerate(config):
            pio.adjust(handles[idx], control[3])
        pio.write_batch()

def main():
    """Main function to run the ControlGrid command line tool.

    This function initializes the ControlGrid with command line arguments
    and prints the output based on the provided options.
    It handles exceptions and prints error messages if any issues arise.

    Returns:
        int: Exit code, 0 for success, 1 for failure.
    """
    try:
        grid = ControlGrid(sys.argv[1:])
        stdout = grid.run()
        if stdout:
            print(stdout)
    except Exception as e:
        if "GEOPM_DEBUG" in os.environ:
            raise
        print(f"Error: {e}")
        return 1
    return 0

if __name__ == "__main__":
    sys.exit(main())
