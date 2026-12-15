"""Configuration files and ownership for formal acceptance batches."""
import configparser
import hashlib
import json
from pathlib import Path
import shutil
import stat
import sys

from acceptance import digest


INITIALIZATION_JOURNAL = Path(__file__).with_name('acceptance_initialization.gpjournal')
INITIAL_MACHINE = ('Flashforge AD5X', '0.4', 'Flashforge AD5X 0.4 nozzle')
INITIAL_PROCESS = '0.16mm Standard @FF AD5X'


def read_ini(path):
    config = configparser.ConfigParser(interpolation=None)
    config.optionxform = str
    with path.open(encoding='utf-8') as stream:
        config.read_file(stream)
    return config


def prepare_theme(path, theme):
    if theme is None:
        return
    if theme not in ('light', 'dark'):
        raise ValueError('Scenario theme must be light or dark')
    if path.exists():
        config = read_ini(path)
    else:
        config = configparser.ConfigParser(interpolation=None)
        config.optionxform = str
    if not config.has_section('General'):
        config.add_section('General')
    value = '0' if theme == 'light' else '1'
    if config.get('General', 'darkMode', fallback=None) != value:
        config['General']['darkMode'] = value
        with path.open('w', encoding='utf-8') as stream:
            config.write(stream)


def configuration_files(root):
    """Hash regular files from the App-owned tree without following redirects."""
    files = {}

    def visit(path):
        info = path.lstat()
        if (stat.S_ISLNK(info.st_mode) or
                getattr(info, 'st_file_attributes', 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT):
            raise ValueError('Configuration contains a redirected path')
        if stat.S_ISDIR(info.st_mode):
            for child in sorted(path.iterdir()):
                visit(child)
        elif stat.S_ISREG(info.st_mode) and info.st_nlink == 1:
            files[path.relative_to(root).as_posix()] = digest(path)
        else:
            raise ValueError('Configuration contains a non-regular or shared file')
    visit(root)
    return files


def seal_configuration(root):
    files = configuration_files(root)
    try:
        ini = read_ini(root / 'GPlatform.ini')
        render = read_ini(root / 'render.ini')
        selection = json.loads((root / 'slicing/selection.conf').read_text(encoding='utf-8'))
        active = tuple(selection['active'][key] for key in ('model', 'variant', 'machine'))
        model, variant, printer = INITIAL_MACHINE
        process = selection['printers'][model][variant][printer]['process']
        ini_ready = (ini.get('General', 'darkMode') == '0' and
                     not ini.getboolean('notifications', 'desktopEnabled'))
        render_ready = (render.getboolean('Quality', 'Antialiasing') and
                        render.get('Quality', 'AntialiasingType') == 'FXAA')
    except (OSError, ValueError, TypeError, KeyError, configparser.Error) as exc:
        raise ValueError('Initialization did not persist the required configuration files and keys') from exc
    if not ini_ready or not render_ready or active != INITIAL_MACHINE or process != INITIAL_PROCESS:
        raise ValueError('Persisted initialization settings differ from the batch baseline')
    return dict(seedSha256=hashlib.sha256(json.dumps(files, sort_keys=True).encode()).hexdigest(),
                files=files)


def configuration_environment(root, environment):
    # Route the owned App's Release diagnostics to the session's captured log.
    overrides = dict(environment or {}, GPLATFORM_CONFIG_ROOT=str(root), GP_LOG_CONSOLE='1')
    # libslicer creates model work files under the process temporary directory.
    # Keep them under the same ownership and cleanup as the App's configuration.
    scratch = root.with_name('tmp')
    scratch.mkdir()
    overrides.update(TMPDIR=str(scratch), TMP=str(scratch), TEMP=str(scratch))
    # Keep the owned Mac application's logs and other Qt data off the desktop
    # profile as well. They are outside the configuration copied to each case.
    if sys.platform == 'darwin':
        home = root.with_name('home')
        home.mkdir()
        overrides.update(HOME=str(home), CFFIXED_USER_HOME=str(home))
    return overrides


def owned_application_exited(execution):
    return (type(execution.get('applicationPid')) is int and
            type(execution.get('applicationExitCode')) is int and
            execution.get('applicationKeptOpen') is False)


def cleanup_configuration(workspace, report, *, safe):
    if not safe:
        report['cleanupError'] = 'Owned App exit or evidence collection could not be confirmed'
    else:
        try:
            shutil.rmtree(workspace)
        except OSError as exc:
            report['cleanupError'] = str(exc)
    report['configurationRemoved'] = 'cleanupError' not in report
