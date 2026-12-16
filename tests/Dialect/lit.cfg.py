"""Run FileCheck on graph-opt output with LLVM's integrated test runner."""
import os
import shlex
import lit.formats

config.name = "GraphC dialect"
config.test_format = lit.formats.ShTest(execute_external=False)
config.suffixes = [".mlir"]
config.test_source_root = os.path.dirname(__file__)
config.test_exec_root = lit_config.params["exec_root"]
for name in ("graph_opt", "filecheck"):
    config.substitutions.append(("%" + name, shlex.quote(lit_config.params[name])))
