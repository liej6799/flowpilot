import os
import runpy

# Ensure DBC lookup and ZMQ messaging work cleanly in manager and all forked child processes
os.environ["BASEDIR"] = os.getcwd()
os.environ["ZMQ"] = "1"

import system.version
import openpilot.system.version
system.version.get_short_branch = lambda *args, **kwargs: "Release"
openpilot.system.version.get_short_branch = lambda *args, **kwargs: "Release"

runpy.run_module("openpilot.selfdrive.manager.manager", run_name="__main__")
