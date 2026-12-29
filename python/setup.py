import os

from pybind11.setup_helpers import Pybind11Extension, build_ext
from setuptools import setup

ROOT = os.path.dirname(os.path.abspath(__file__))
BUILD = os.environ.get("JSFS_BUILD", os.path.abspath(os.path.join(ROOT, "..", "build")))

INCLUDES = [
    os.path.join(ROOT, "..", "src", "client", "include"),
    os.path.join(ROOT, "..", "src", "common", "include"),
    os.path.join(ROOT, "..", "src", "meta", "include"),
    os.path.join(ROOT, "..", "src", "pool", "include"),
    os.path.join(ROOT, "..", "src", "pool", "mf_adapter"),
    os.path.join(ROOT, "..", "src", "pool", "mf_adapter", "device"),
    os.path.join(ROOT, "..", "src", "pool", "pool_service", "include"),
    os.path.join(ROOT, "..", "src", "control", "include"),
    os.path.join(ROOT, "..", "include"),
]

LIBS = [
    os.path.join(BUILD, "src", "client", "libjsfs_client.a"),
    os.path.join(BUILD, "src", "meta", "libjsfs_meta.a"),
    os.path.join(BUILD, "src", "control", "libjsfs_control.a"),
    os.path.join(BUILD, "src", "pool", "libjsfs_pool.a"),
    os.path.join(BUILD, "src", "pool", "mf_adapter", "libjsfs_pool_mf.a"),
    os.path.join(BUILD, "src", "pool", "posix_shm_adapter", "libjsfs_pool_shm.a"),
    os.path.join(BUILD, "src", "pool", "pool_service", "libjsfs_pool_service.a"),
    os.path.join(BUILD, "src", "common", "libjsfs_common.a"),
]

for lib in LIBS:
    if not os.path.exists(lib):
        raise FileNotFoundError("static library missing (build first): " + lib)

ext = Pybind11Extension(
    "jsfs",
    sources=[os.path.join(ROOT, "jsfs_module.cc")],
    include_dirs=INCLUDES,
    extra_objects=LIBS,
    extra_link_args=["-pthread"],
)

setup(
    name="jsfs",
    version="0.1.0",
    description="JSFS SDK python binding",
    ext_modules=[ext],
    cmdclass={"build_ext": build_ext},
)
