from os.path import join
import shutil

from pythonforandroid.recipe import Recipe
from pythonforandroid.recipes.numpy import NumpyRecipe as UpstreamNumpyRecipe

SITECUSTOMIZE_PY = '''"""Expose hostpython3 native-build extension modules to isolated cross-build venvs."""
import os
import sys

_build_dir = os.path.join(
    os.path.dirname(os.path.dirname(os.path.abspath(__file__))),
    "native-build",
    "build",
)
if os.path.isdir(_build_dir):
    for _entry in os.listdir(_build_dir):
        if _entry.startswith("lib."):
            _ext_dir = os.path.join(_build_dir, _entry)
            if os.path.isdir(_ext_dir) and _ext_dir not in sys.path:
                sys.path.insert(0, _ext_dir)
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
