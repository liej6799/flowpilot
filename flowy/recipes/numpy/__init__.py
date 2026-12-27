from os.path import join
import shutil

from pythonforandroid.recipe import Recipe
from pythonforandroid.recipes.numpy import NumpyRecipe as UpstreamNumpyRecipe

SITECUSTOMIZE_PY = '''"""Expose hostpython3 native-build extension modules to isolated cross-build venvs."""
import os
import sys

_hostpy_root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
_build_dir = os.path.join(_hostpy_root, "native-build", "build")
if os.path.isdir(_build_dir):
    for _entry in os.listdir(_build_dir):
        if _entry.startswith("lib."):
            _ext_dir = os.path.join(_build_dir, _entry)
            if os.path.isdir(_ext_dir) and _ext_dir not in sys.path:
                sys.path.insert(0, _ext_dir)

# Only expose hostpython3's site-packages (e.g. Cython) inside `python -m build`
# isolated build-env-* venvs so `python3 -m venv venv` + ensurepip still installs venv/bin/pip.
if os.path.basename(sys.prefix).startswith("build-env-"):
    _host_site = os.path.join(_hostpy_root, "native-build", "Lib", "site-packages")
    if os.path.isdir(_host_site) and _host_site not in sys.path:
        sys.path.append(_host_site)
'''


class NumpyRecipe(UpstreamNumpyRecipe):
    def get_recipe_env(self, arch, **kwargs):
        env = super().get_recipe_env(arch, **kwargs)
        system_ninja = shutil.which('ninja') or '/usr/bin/ninja'
        env['NINJA'] = system_ninja
        return env

    def build_arch(self, arch):
        hostpython_dir = Recipe.get_recipe('hostpython3', self.ctx).get_build_dir(arch.arch)
        sitecustomize_path = join(hostpython_dir, 'Lib', 'sitecustomize.py')
        with open(sitecustomize_path, 'w', encoding='utf-8') as f:
            f.write(SITECUSTOMIZE_PY)
        super().build_arch(arch)


recipe = NumpyRecipe()
