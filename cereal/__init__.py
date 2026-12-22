# pylint: skip-file
import os
import capnp

# On Android, pycapnp/kj cannot traverse from "/" through "/data" due to SELinux,
# so load schemas relative to app root cwd ("cereal/").
CEREAL_PATH = "cereal" if "ANDROID_DATA" in os.environ else os.path.dirname(os.path.abspath(__file__))
capnp.remove_import_hook()

log = capnp.load(os.path.join(CEREAL_PATH, "log.capnp"))
car = capnp.load(os.path.join(CEREAL_PATH, "car.capnp"))
custom = capnp.load(os.path.join(CEREAL_PATH, "custom.capnp"))

