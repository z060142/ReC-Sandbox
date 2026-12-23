// CrythonNative - pure-Python part of the module, executed inside
// CrythonNative.__dict__ right after the native bindings are registered.
// Kept below MSVC's 16 KB string-literal limit.
R"CRYTHON(
import os as _os
import sys as _sys
import runpy as _runpy
import traceback as _traceback
import concurrent.futures as _futures


def call_on_main_thread(fn, *args, **kwargs):
    """Run fn(*args, **kwargs) on the editor main thread.

    Safe to call from any Python thread. Returns a concurrent.futures.Future
    holding the result (or the exception). When already on the main thread the
    call runs immediately and the returned future is already done.
    """
    future = _futures.Future()
    if is_main_thread():
        if future.set_running_or_notify_cancel():
            try:
                future.set_result(fn(*args, **kwargs))
            except BaseException as error:  # noqa: B902 - forwarded to the caller
                future.set_exception(error)
        return future
    _post(fn, args, kwargs, future)
    return future


def run_on_main_thread(fn, *args, **kwargs):
    """Blocking variant of call_on_main_thread(): returns fn's result or re-raises.

    Do not call it from a worker thread the main thread is waiting for.
    """
    return call_on_main_thread(fn, *args, **kwargs).result()


def main_thread(fn):
    """Decorator: calls from worker threads are marshalled to the main thread (blocking)."""
    import functools

    @functools.wraps(fn)
    def wrapper(*args, **kwargs):
        if is_main_thread():
            return fn(*args, **kwargs)
        return run_on_main_thread(fn, *args, **kwargs)
    return wrapper


def run_file(path, argv=None, run_name="__main__", init_globals=None, keep_path=False):
    """Run a Python file in its own namespace (unlike general.run_file).

    * __file__ is correct and the script does not share __main__ globals.
    * sys.argv is [path] + argv while the script runs.
    * the script's folder is on sys.path while it runs (kept with keep_path=True).
    No editor command string is built, so quotes/spaces in paths are harmless.
    Returns the script's resulting globals dict.
    """
    path = _os.path.abspath(_os.fspath(path))
    folder = _os.path.dirname(path)
    old_argv = list(getattr(_sys, "argv", []))
    _sys.argv = [path] + [str(arg) for arg in (argv or [])]
    inserted = folder not in _sys.path
    if inserted:
        _sys.path.insert(0, folder)
    try:
        return _runpy.run_path(path, init_globals=init_globals, run_name=run_name)
    finally:
        _sys.argv = old_argv
        if inserted and not keep_path:
            try:
                _sys.path.remove(folder)
            except ValueError:
                pass


_loaded_plugins = []
_PLUGIN_DIR_NAME = "crython_plugins"


def plugin_folders():
    """Folders scanned for <name>/startup.py when the editor starts.

    1. <engine>/Editor/Python/crython_plugins
    2. <project>/Editor/Python/crython_plugins
    3. every entry of the CRYTHON_PLUGIN_PATH environment variable
    """
    folders = []

    def add(folder):
        if folder:
            folder = _os.path.normpath(folder)
            if _os.path.isdir(folder) and _os.path.normcase(folder) not in [_os.path.normcase(f) for f in folders]:
                folders.append(folder)

    try:
        add(_os.path.join(system.engine_root(), "Editor", "Python", _PLUGIN_DIR_NAME))
    except Exception:  # noqa
        pass
    try:
        add(_os.path.join(system.project_root(), "Editor", "Python", _PLUGIN_DIR_NAME))
    except Exception:  # noqa
        pass
    for entry in _os.environ.get("CRYTHON_PLUGIN_PATH", "").split(_os.pathsep):
        add(entry.strip())
    return folders


def loaded_plugins():
    """[(name, startup.py path, ok)] for every plugin loaded at start-up."""
    return list(_loaded_plugins)


def load_plugin(folder):
    """Run <folder>/startup.py as a plugin (own namespace, folder kept on sys.path)."""
    folder = _os.path.abspath(_os.fspath(folder))
    startup = _os.path.join(folder, "startup.py")
    name = _os.path.basename(folder)
    try:
        run_file(startup, run_name="__crython_plugin__", keep_path=True)
    except BaseException:  # noqa: B902 - a broken plugin must not stop the others
        _loaded_plugins.append((name, startup, False))
        _sys.stderr.write("[CrythonNative] plugin '%s' failed:\n%s" % (name, _traceback.format_exc()))
        return False
    _loaded_plugins.append((name, startup, True))
    try:
        system.log_always("[CrythonNative] plugin '%s' loaded" % name)
    except Exception:  # noqa
        pass
    return True


def _load_startup_plugins():
    for folder in plugin_folders():
        try:
            names = sorted(_os.listdir(folder))
        except OSError:
            continue
        for name in names:
            plugin = _os.path.join(folder, name)
            if _os.path.isfile(_os.path.join(plugin, "startup.py")):
                load_plugin(plugin)
)CRYTHON"
