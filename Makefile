PROJ_DIR := $(dir $(abspath $(lastword $(MAKEFILE_LIST))))

EXT_NAME=erpl_edi
EXT_CONFIG=${PROJ_DIR}extension_config.cmake
VCPKG_TOOLCHAIN_PATH?=${VCPKG_ROOT}/scripts/buildsystems/vcpkg.cmake

include extension-ci-tools/makefiles/duckdb_extension.Makefile
-include make/edi.mk
