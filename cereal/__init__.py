# pylint: skip-file
import os
import capnp

# On Android, pycapnp/kj cannot traverse from "/" through "/data" due to SELinux,
# so load schemas relative to app root cwd ("cereal/").
CEREAL_PATH = "cereal" if "ANDROID_DATA" in os.environ else os.path.dirname(os.path.abspath(__file__))
capnp.remove_import_hook()

# pycapnp 2.x changed _StructModule.from_bytes() into a context manager;
# LegacyPilot (pycapnp 1.x) calls Struct.from_bytes(...) directly for a Reader/Builder.
if hasattr(capnp.lib.capnp, "_StructModule") and not getattr(
    capnp.lib.capnp._StructModule.from_bytes, "_legacypilot_patched", False
):
  _orig_from_bytes = capnp.lib.capnp._StructModule.from_bytes

  def _from_bytes_compat(self, buf, traversal_limit_in_words=None, nesting_limit=None, builder=False):
    res = _orig_from_bytes(self, buf, traversal_limit_in_words, nesting_limit, builder)
    if hasattr(res, "__enter__"):
      with res as msg:
        return msg
    return res

  _from_bytes_compat._legacypilot_patched = True
  capnp.lib.capnp._StructModule.from_bytes = _from_bytes_compat

log = capnp.load(os.path.join(CEREAL_PATH, "log.capnp"))
car = capnp.load(os.path.join(CEREAL_PATH, "car.capnp"))
custom = capnp.load(os.path.join(CEREAL_PATH, "custom.capnp"))

