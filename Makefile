# SPDX-License-Identifier: GPL-3.0-or-later
CC ?= cc
BYTE_OBJECT = build/bytes.o
MODULE_FLAGS = -ffreestanding -fno-builtin -fno-stack-protector -fno-tree-loop-distribute-patterns -mno-red-zone -mgeneral-regs-only -fcf-protection=none -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=0 -nostdlib -Wl,-Bsymbolic,-z,defs,-z,noexecstack,-z,relro,-z,now,-z,nopack-relative-relocs,-z,max-page-size=4096
ifneq ($(findstring -fsanitize=,$(CFLAGS)),)
BYTE_OBJECT =
MODULE_FLAGS = -Wl,-z,defs
endif
CFLAGS ?= -O2
BASE = -std=c11 -Wall -Wextra -Werror -I Libraries/include
SRC = native/filesystems/vmfs6/vmfs6.c
HDR = $(wildcard native/filesystems/vmfs6/*.h) Libraries/include/infiltratr/filesystem_session_v2.h
.PHONY: all check clean
all: build/VMFS6.so
build/VMFS6.so: $(SRC) $(HDR) Makefile $(BYTE_OBJECT)
	mkdir -p build
	$(CC) $(BASE) $(CFLAGS) -fPIC -fvisibility=hidden -shared $(MODULE_FLAGS) -o $@ $(SRC) $(BYTE_OBJECT)
ifeq ($(findstring -fsanitize=,$(CFLAGS)),)
	bash tests/check-single-driver.sh $@
endif
build/test_vmfs6: tests/test_vmfs6.c Libraries/tests/filesystem_reader_lifetime.h
	mkdir -p build
	$(CC) $(BASE) $(CFLAGS) -o $@ $< -ldl -pthread
build/test_offline: tests/test_offline.c Makefile
	mkdir -p build
	$(CC) $(BASE) $(CFLAGS) -o $@ $< -ldl
check: all build/test_vmfs6 build/test_offline
	test "$$(nm -D --defined-only build/VMFS6.so | awk '{print $$3}')" = infiltrator_filesystem_api_v2
	build/test_vmfs6 ./build/VMFS6.so
	@set -e; d=$$(mktemp -d); trap 'rm -rf "$$d"' EXIT; \
	for s in 512 4096; do build/test_offline ./build/VMFS6.so "$$d/test-$$s.img" $$s; done
clean:
	rm -rf build

# Requires an independently captured partition and a payload copied from
# that same datastore by its original implementation. Never generate a
# synthetic volume or use the VMFS3 upstream test.img as a substitute.
.PHONY: check-real
check-real: check
	test -n "$(IMAGE)" && test -f "$(IMAGE)"
	test -n "$(PAYLOAD_PATH)" && test -f "$(EXPECTED)"
	test -n "$(IMAGE_SHA256)"
	printf '%s  %s\n' "$(IMAGE_SHA256)" "$(IMAGE)" | sha256sum -c -
	build/test_vmfs6 ./build/VMFS6.so "$(IMAGE)" "$(PAYLOAD_PATH)" "$(EXPECTED)"
	printf '%s  %s\n' "$(IMAGE_SHA256)" "$(IMAGE)" | sha256sum -c -

# Neither target changes the published documentation-only release.
.PHONY: check-candidate
check-candidate:
	bash scripts/runtime-candidate.sh "$(CURDIR)/build/candidate"

# Optional Debian reference-reader comparison on a generated image.
.PHONY: check-interchange
check-interchange: check check-candidate
	python3 tests/interchange.py

# The compiler may emit block copies after whole-program optimisation.
build/bytes.o: native/bytes.c Makefile
	mkdir -p build
	$(CC) $(BASE) $(CFLAGS) -fno-lto -fPIC -fvisibility=hidden -ffreestanding -fno-builtin -fno-stack-protector -fno-tree-loop-distribute-patterns -mno-red-zone -mgeneral-regs-only -fcf-protection=none -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=0 -c $< -o $@
