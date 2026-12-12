PROJ_DIR := $(dir $(abspath $(lastword $(MAKEFILE_LIST))))

EXT_NAME=erpl_edi
EXT_CONFIG=${PROJ_DIR}extension_config.cmake
VCPKG_TOOLCHAIN_PATH?=${VCPKG_ROOT}/scripts/buildsystems/vcpkg.cmake
# The duckdb submodule is a shallow v2.0.1 checkout; without this the build calls itself by the
# commit hash, and INSTALL of official extensions (httpfs) looks for a path that does not exist.
OVERRIDE_GIT_DESCRIBE?=v2.0.1

include extension-ci-tools/makefiles/duckdb_extension.Makefile
-include make/edi.mk
