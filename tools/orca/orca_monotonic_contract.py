"""Narrow, independent oracle for the frozen 20 mm cube's monotonic surfaces.

This is a test decoder for that catalog's absolute-XYZ, linear, single-tool
G-code dialect, not a production interpreter. Unknown commands fail closed.
Equivalent monotonic traversal and collinear segmentation are compared spatially.
"""
import collections
import math
import re

_WORD = re.compile(r'([A-Z])([+-]?(?:\d+(?:\.\d*)?|\.\d+)(?:[eE][+-]?\d+)?)')
_SURFACES = {'Bottom surface', 'Internal solid infill', 'Top surface'}
_CONTROLS = {'G21', 'G90', 'G28', 'M82', 'M83', 'M104', 'M109', 'M190',
             'M140', 'M201', 'M203', 'M205', 'M84'}


def decode(data, contract):
    position, extruder, feed, acceleration, layer, z = (0., 0., 0.), 0., 0., None, -1, None
    role, width, height, relative_e = '', None, None, False
    moves, controls, layers = [], [], []
    travel_feeds = collections.defaultdict(set)
    bed_min, bed_max = contract['bedMinMm'], contract['bedMaxMm']
    for number, raw in enumerate(data.decode('utf-8').splitlines(), 1):
        if raw.startswith(';LAYER_CHANGE'):
            layer += 1
        elif raw.startswith(';Z:'):
            z = float(raw[3:]); layers.append(z)
        elif raw.startswith(';TYPE:'):
            role = raw[6:].strip()
        elif raw.startswith(';WIDTH:'):
            width = float(raw[7:])
        elif raw.startswith(';HEIGHT:'):
            height = float(raw[8:])
        code = raw.split(';', 1)[0].strip()
        if not code:
            continue
        match = re.match(r'^([GMT]\d+)\s*(.*)$', code)
        if not match:
            raise ValueError(f'line {number}: unsupported command')
        command, tail = match.groups()
        tokens = _WORD.findall(tail)
        if _WORD.sub('', tail).strip() or len({key for key, _ in tokens}) != len(tokens):
            raise ValueError(f'line {number}: unsupported or duplicate parameter')
        words = {key: float(value) for key, value in tokens}
        if not all(math.isfinite(value) for value in words.values()):
            raise ValueError(f'line {number}: non-finite parameter')
        if command in ('G0', 'G1'):
            if set(words) - set('XYZEF'):
                raise ValueError(f'line {number}: unsupported motion axis')
            end = tuple(words.get(axis, position[i]) for i, axis in enumerate('XYZ'))
            feed = words.get('F', feed)
            delta = words.get('E', 0.) if relative_e else words.get('E', extruder) - extruder
            extruder = extruder + delta
            if layer >= 0 and (delta < 0 or end == position) and abs(delta) > contract['maxRetractionMm'] + 1e-5:
                raise ValueError(f'line {number}: excessive retraction/unretraction')
            if feed <= 0 or any(a < lo - .001 or a > hi + .001 for a, lo, hi in zip(end, bed_min, bed_max)):
                raise ValueError(f'line {number}: illegal feedrate or machine travel')
            if delta > 0 and math.dist(position, end) > 1e-8:
                if layer < 0 or z is None or width is None or height is None or width <= 0 or height <= 0:
                    raise ValueError(f'line {number}: missing deposition metadata')
                if abs(end[2] - z) > .001 or abs(position[2] - z) > .001:
                    raise ValueError(f'line {number}: deposition outside declared layer')
                moves.append({'start': position, 'end': end, 'e': delta, 'feed': feed,
                              'eTolerance': (0.5 if relative_e else 1.) * 10 ** -contract['extrusionDecimalPlaces'],
                              'acceleration': acceleration, 'width': width, 'height': height,
                              'role': role, 'layer': layer, 'z': z})
            elif end != position:
                travel_feeds[layer].add(feed)
            position = end
        elif command == 'G92':
            if set(words) != {'E'}:
                raise ValueError('this contract supports only extruder resets')
            extruder = words['E']
        elif command == 'M204':
            if set(words) == {'S'} and words['S'] > 0:
                acceleration = words['S']
            elif 'P' in words and not (set(words) - set('PRT')) and all(value > 0 for value in words.values()):
                acceleration = words['P']
                controls.append((layer, code))
            else:
                raise ValueError('this contract requires positive M204 S or P/R/T acceleration')
        elif command == 'T0':
            controls.append((layer, code))
        elif command in _CONTROLS or command == 'M106':
            controls.append((layer, code))
            if command == 'M83': relative_e = True
            elif command == 'M82': relative_e = False
            elif command == 'G28':
                position = tuple(0. if not words or axis in words else position[i]
                                 for i, axis in enumerate('XYZ'))
        else:
            raise ValueError(f'line {number}: unsupported command {command}')
    if not moves or layer + 1 != len(layers):
        raise ValueError('missing deposition or inconsistent layer metadata')
    return {'moves': moves, 'layers': layers, 'controls': controls, 'travelFeeds': dict(travel_feeds)}


def _distance2(point, move):
    a, b = move['start'], move['end']
    dx, dy = b[0] - a[0], b[1] - a[1]
    length2 = dx * dx + dy * dy
    t = min(1., max(0., ((point[0] - a[0]) * dx + (point[1] - a[1]) * dy) / length2)) if length2 else 0.
    return (point[0] - a[0] - t * dx) ** 2 + (point[1] - a[1] - t * dy) ** 2


def _coverage(moves, contract):
    # A fixed grid in the cube's solid interior; binning only accelerates the
    # independent point-to-extrusion-bead distance calculation.
    bins = collections.defaultdict(list)
    epsilon = contract['coordinateToleranceMm']
    for move in moves:
        radius = move['width'] / 2 + epsilon
        a, b = move['start'], move['end']
        for x in range(math.floor(min(a[0], b[0]) - radius), math.floor(max(a[0], b[0]) + radius) + 1):
            for y in range(math.floor(min(a[1], b[1]) - radius), math.floor(max(a[1], b[1]) + radius) + 1):
                bins[x, y].append((move, radius * radius))
    lo, hi, step = contract['solidInteriorMinMm'], contract['solidInteriorMaxMm'], contract['coverageStepMm']
    count = uncovered = 0
    for x in range(round((hi[0] - lo[0]) / step) + 1):
        for y in range(round((hi[1] - lo[1]) / step) + 1):
            point = (lo[0] + x * step, lo[1] + y * step)
            count += 1
            if not any(_distance2(point, move) <= radius2 for move, radius2 in bins[math.floor(point[0]), math.floor(point[1])]):
                uncovered += 1
    return {'samples': count, 'uncovered': uncovered}


def _spatial_checks(reference, candidate, tolerance):
    # Use a common line/interval partition for both outputs. Direction, order
    # and G1 subdivision disappear, but overlapping/extra deposition and the
    # parameters/extrusion at each physical interval remain observable.
    groups = []
    entries = [(side, move) for side, moves in enumerate((reference, candidate)) for move in moves]
    for side, move in sorted(entries, key=lambda entry: math.dist(entry[1]['start'], entry[1]['end']), reverse=True):
        a, b = move['start'], move['end']
        length = math.dist(a, b)
        direction = ((b[0] - a[0]) / length, (b[1] - a[1]) / length)
        for group in groups:
            origin, axis = group['origin'], group['axis']
            if (abs(direction[0] * axis[0] + direction[1] * axis[1]) >= .99999999
                    and all(abs((point[0] - origin[0]) * axis[1] - (point[1] - origin[1]) * axis[0]) <= tolerance
                            for point in (a, b))):
                break
        else:
            group = {'origin': a, 'axis': direction, 'moves': []}
            groups.append(group)
        origin, axis = group['origin'], group['axis']
        ends = sorted((point[0] - origin[0]) * axis[0] + (point[1] - origin[1]) * axis[1] for point in (a, b))
        group['moves'].append((side, move, ends, length))

    mismatches = {'geometry': 0, 'extrusion': 0, 'processParameters': 0}
    intervals = 0
    fields = ('feed', 'acceleration', 'width', 'height')
    for group in groups:
        # Snap only endpoints within the declared coordinate tolerance. Do not
        # chain nearby endpoints into an arbitrarily large tolerance window.
        clusters = []
        for value in sorted({end for _, _, ends, _ in group['moves'] for end in ends}):
            if (not clusters or value - clusters[-1][0] > tolerance
                    or any(clusters[-1][0] <= ends[0] < ends[1] <= value
                           for _, _, ends, _ in group['moves'])):
                clusters.append([value])
            else:
                clusters[-1].append(value)
        snapped = {value: sum(cluster) / len(cluster) for cluster in clusters for value in cluster}
        boundaries = sorted(set(snapped.values()))
        for lo, hi in zip(boundaries, boundaries[1:]):
            midpoint = (lo + hi) / 2
            active = [[], []]
            for side, move, ends, length in group['moves']:
                if snapped[ends[0]] < midpoint < snapped[ends[1]]:
                    active[side].append((move, length))
            if not any(active):
                continue
            intervals += 1
            if len(active[0]) != len(active[1]):
                mismatches['geometry'] += 1
                continue
            def order(entry):
                move, length = entry
                return repr(tuple(move[field] for field in fields)), move['e'] / length
            for (expected, expected_length), (actual, actual_length) in zip(sorted(active[0], key=order), sorted(active[1], key=order)):
                if any(expected[field] != actual[field] for field in fields):
                    mismatches['processParameters'] += 1
                # Compare extrusion per millimetre at this location. A surplus
                # on one line cannot cancel a deficit elsewhere in the layer.
                allowance = expected['eTolerance'] / expected_length + actual['eTolerance'] / actual_length
                if abs(expected['e'] / expected_length - actual['e'] / actual_length) > allowance + 1e-9:
                    mismatches['extrusion'] += 1
        # A whole line shorter than the coordinate tolerance must not vanish.
        if len(boundaries) < 2:
            mismatches['geometry'] += 1
    return intervals, mismatches


def compare(expected_raw, actual_raw, contract):
    if contract.get('mode') != 'monotonic-surface-v1':
        raise ValueError('unsupported monotonic acceptance contract')
    expected, actual = decode(expected_raw, contract), decode(actual_raw, contract)
    errors, surfaces = [], []
    wanted = contract['layerCount']
    if expected['layers'] != actual['layers'] or len(actual['layers']) != wanted:
        errors.append('layer count/heights changed')
    if expected['controls'] != actual['controls']:
        errors.append('machine, temperature, fan or extrusion-mode controls changed')
    if expected['travelFeeds'] != actual['travelFeeds']:
        errors.append('travel feedrate values changed')
    def key(move): return move['layer'], move['role']
    expected_groups, actual_groups = collections.defaultdict(list), collections.defaultdict(list)
    for move in expected['moves']: expected_groups[key(move)].append(move)
    for move in actual['moves']: actual_groups[key(move)].append(move)
    if set(expected_groups) != set(actual_groups): errors.append('deposition features added or removed')
    for group, reference in expected_groups.items():
        candidate = actual_groups.get(group, [])
        if not candidate: continue
        if group[1] not in _SURFACES or group[0] not in contract['fullSolidLayers']:
            # Keep deterministic features strict, including their direction,
            # nominal speed, bead geometry, extrusion and acceleration.
            if reference != candidate: errors.append(f'{group}: non-monotonic deposition changed')
            continue
        first_geometry_error = len(errors)
        checks = {'layer': group[0], 'role': group[1]}
        for label, entries in [('baseline', reference), ('candidate', candidate)]:
            coverage = _coverage(entries, contract)
            checks[label + 'Coverage'] = coverage
            if coverage['uncovered']: errors.append(f'{group}: {label} has uncovered solid interior')
            if any(not all(lo - .001 <= value <= hi + .001 for point in (move['start'], move['end'])
                           for value, lo, hi in zip(point[:2], contract['modelMinMm'], contract['modelMaxMm'])) for move in entries):
                errors.append(f'{group}: {label} deposition escaped model bounds')
        intervals, mismatches = _spatial_checks(reference, candidate, contract['coordinateToleranceMm'])
        checks['spatialIntervalsChecked'] = intervals
        checks['spatialMismatchCounts'] = mismatches
        if mismatches['geometry']:
            errors.append(f'{group}: fill-line positions/spacing changed')
        checks['geometryPassed'] = len(errors) == first_geometry_error
        checks['referenceExtrusionMm'] = sum(move['e'] for move in reference)
        checks['candidateExtrusionMm'] = sum(move['e'] for move in candidate)
        # Independent E words are rounded to five decimal places by this
        # catalog: use their worst-case accumulated quantization error only.
        allowance = sum(move['eTolerance'] for move in reference + candidate) + 1e-9
        checks['extrusionQuantizationAllowanceMm'] = allowance
        if abs(checks['referenceExtrusionMm'] - checks['candidateExtrusionMm']) > allowance:
            errors.append(f'{group}: extrusion amount changed beyond G-code quantization')
            checks['extrusionPassed'] = False
        else:
            checks['extrusionPassed'] = True
        if mismatches['extrusion']:
            errors.append(f'{group}: local extrusion per length changed beyond G-code quantization')
            checks['extrusionPassed'] = False
        if mismatches['geometry']:
            # No one-to-one spatial mapping means local process/flow equality
            # has not been established, even if aggregate values agree.
            checks['extrusionPassed'] = False
        if mismatches['processParameters']:
            errors.append(f'{group}: spatial feed/acceleration/width/height assignment changed')
        checks['processParametersPassed'] = not (mismatches['processParameters'] or mismatches['geometry'])
        surfaces.append(checks)
    if not surfaces: errors.append('no monotonic surface was checked')
    return {'passed': not errors, 'errors': errors, 'surfaces': surfaces,
            'allowedVariation': 'equivalent monotonic direction, start, traversal order and collinear segmentation'}
