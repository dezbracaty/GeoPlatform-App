"""Window checks and the fixed GPlatform scenario display profile."""

import math
import sys


WINDOW_PROFILE = {
    "window": {"objectName": "gplatform.main"},
    "logicalSize": [1382, 954],
}


def logical_window_size(info):
    size = info.get("logicalSize")
    if (not isinstance(size, list) or len(size) != 2 or
            any(type(value) is not int or value <= 0 for value in size)):
        raise ValueError(f"Invalid logical window size: {size}")
    return size


def window_size_argument(profile):
    width, height = logical_window_size(profile)
    return f"{width}x{height}"


def validate_preconditions(preconditions):
    if not isinstance(preconditions, dict):
        raise ValueError("metadata.preconditions must be an object")
    logical = preconditions.get("mainWindowLogicalSize", WINDOW_PROFILE["logicalSize"])
    if logical != WINDOW_PROFILE["logicalSize"]:
        raise ValueError(f"Scenario logical window {logical} conflicts with {WINDOW_PROFILE['logicalSize']}")
    # Legacy DPR/imageSize describe the baseline, not the current display.
    dpr = preconditions.get("devicePixelRatio")
    if dpr is not None:
        device_pixel_ratio({"devicePixelRatio": dpr})
    size = preconditions.get("imageSize")
    if size is not None and (not isinstance(size, list) or len(size) != 2 or
            any(type(value) is not int or value <= 0 for value in size)):
        raise ValueError(f"Invalid baseline imageSize: {size}")


def process_environment(inherited, scenario, *, environment_overrides=None):
    environment = dict(inherited)
    environment.update(scenario)
    # Preserve native scaling by default. A caller may explicitly configure
    # its test child after ambient/scenario scaling overrides are cleared.
    for key in ("QT_DEVICE_PIXEL_RATIO", "QT_AUTO_SCREEN_SCALE_FACTOR", "QT_FONT_DPI",
                "QT_SCALE_FACTOR", "QT_SCREEN_SCALE_FACTORS", "QT_ENABLE_HIGHDPI_SCALING",
                "QT_SCALE_FACTOR_ROUNDING_POLICY"):
        environment.pop(key, None)
    if environment_overrides is not None:
        if not isinstance(environment_overrides, dict):
            raise ValueError("environment_overrides must be an object")
        for key, value in environment_overrides.items():
            if (not isinstance(key, str) or not key or "=" in key or "\0" in key or
                    not isinstance(value, str) or "\0" in value):
                raise ValueError("environment_overrides requires valid string keys and values")
        if sys.platform == "win32" and "GPLATFORM_CONFIG_ROOT" in environment_overrides:
            # Windows environment variable names are case-insensitive.
            environment = {key: value for key, value in environment.items()
                           if key.upper() not in environment_overrides}
        environment.update(environment_overrides)
    return environment


def device_pixel_ratio(info):
    value = info.get("devicePixelRatio")
    if (isinstance(value, bool) or not isinstance(value, (int, float)) or
            not math.isfinite(value) or value <= 0):
        raise RuntimeError(f"Invalid application window DPR: {value}")
    return value


def validate_window_capacity(info, logical_size):
    available = info.get("availableLogicalSize")
    if (not isinstance(available, list) or len(available) != 2 or
            any(isinstance(value, bool) or not isinstance(value, (int, float)) or
                not math.isfinite(value) or value <= 0 for value in available)):
        raise RuntimeError(f"Invalid application screen area: {available}")
    margins = info.get("frameMargins", [0, 0, 0, 0])
    if not isinstance(margins, list) or len(margins) != 4 or any(type(value) is not int for value in margins):
        raise RuntimeError(f"Invalid native frame margins: {margins}")
    left, top, right, bottom = (max(0, value) for value in margins)
    outer = [logical_size[0] + left + right, logical_size[1] + top + bottom]
    if any(actual < required for actual, required in zip(available, outer)):
        raise RuntimeError(f"Journal requires {logical_size[0]}x{logical_size[1]} logical pixels; "
                           f"with the native frame it requires {outer[0]}x{outer[1]}, "
                           f"and the available work area is {available[0]}x{available[1]}. "
                           "Use a larger display or a dedicated virtual display.")


def read_window(client, *, window_profile=WINDOW_PROFILE):
    info = client.window_info((window_profile or WINDOW_PROFILE)["window"])
    if window_profile is not None:
        device_pixel_ratio(info)
        logical_size = window_profile["logicalSize"]
        validate_window_capacity(info, logical_size)
        if info.get("logicalSize") != logical_size or info.get("visibility") != 2:  # QWindow::Windowed
            raise RuntimeError(f"Journal requires a normal {window_size_argument(window_profile)} "
                               f"logical window; current window is {info}. Close the running instance "
                               f"and launch with --window-size {window_size_argument(window_profile)}.")
    return info
