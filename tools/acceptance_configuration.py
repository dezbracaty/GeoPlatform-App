"""Configuration files and ownership for isolated Journal sessions."""
import configparser
import json
import shutil
import stat
import sys

from acceptance import digest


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


def initialization_files(root):
    """Validate and select only the settings reused by normal regression scenes."""
    files = configuration_files(root)
    ini = 'GeoPlatform.ini'
    selection = 'slicing/selection.conf'
    if ini not in files or selection not in files:
        raise ValueError('Initialization did not write the guide and printer settings')
    if not read_ini(root / ini).getboolean('printGuide', 'handled', fallback=False):
        raise ValueError('Initialization did not dismiss the guide')
    active = json.loads((root / selection).read_text(encoding='utf-8'))['active']
    if active['model'] != 'CFSYS Alpha500 Printer':
        raise ValueError('Initialization did not persist A500 as the active printer')
    return {name: files[name] for name in (ini, selection)}


def configuration_environment(root, environment):
    # Route the owned App's Release diagnostics to the session's captured log.
    overrides = dict(environment or {}, GEOPLATFORM_CONFIG_ROOT=str(root), GEOPLATFORM_LOG_CONSOLE='1')
    # libslicer creates model work files under the process temporary directory.
    # Keep them under the same ownership and cleanup as the App's configuration.
    scratch = root.with_name('tmp')
    scratch.mkdir()
    overrides.update(TMPDIR=str(scratch), TMP=str(scratch), TEMP=str(scratch))
    # Keep the owned Mac application's logs and other Qt data off the desktop profile.
    if sys.platform == 'darwin':
        home = root.with_name('home')
        home.mkdir()
        overrides.update(HOME=str(home), CFFIXED_USER_HOME=str(home))
    return overrides


def owned_application_exited(execution):
    return (type(execution.get('applicationPid')) is int and
            type(execution.get('applicationExitCode')) is int and
            execution.get('applicationKeptOpen') is False)


def configuration_released(execution):
    return (owned_application_exited(execution) or
            ('applicationPid' not in execution and not execution.get('applicationKeptOpen')
             and execution.get('success') is False))


def cleanup_configuration(workspace, report, *, safe):
    if not safe:
        report['cleanupError'] = 'Owned App exit or evidence collection could not be confirmed'
    else:
        try:
            shutil.rmtree(workspace)
        except OSError as exc:
            report['cleanupError'] = str(exc)
    report['configurationRemoved'] = 'cleanupError' not in report
