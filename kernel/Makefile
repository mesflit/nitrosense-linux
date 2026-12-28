obj-m := nitrosense_wmi.o

KVER ?= $(if $(KERNELRELEASE),$(KERNELRELEASE),$(shell uname -r))
KDIR ?= /lib/modules/$(KVER)/build
PWD  := $(shell pwd)

ifeq ($(origin LLVM), undefined)
  ifneq ($(wildcard $(KDIR)/.config),)
    ifneq ($(shell grep -s '^CONFIG_CC_IS_CLANG=y$$' $(KDIR)/.config),)
      KBUILD_EXTRA_ARGS += LLVM=1
    endif
  endif
endif

all:
	$(MAKE) --no-print-directory -C "$(KDIR)" M="$(PWD)" $(KBUILD_EXTRA_ARGS) modules

clean:
	$(MAKE) --no-print-directory -C "$(KDIR)" M="$(PWD)" $(KBUILD_EXTRA_ARGS) clean
