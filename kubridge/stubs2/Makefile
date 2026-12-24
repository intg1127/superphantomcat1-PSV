ifdef VITASDK
PREFIX = $(VITASDK)/bin/
endif

ARCH ?= $(PREFIX)arm-vita-eabi
AS = $(ARCH)-as
AR = $(ARCH)-ar
RANLIB = $(ARCH)-ranlib

TARGETS = libkubridge_stub.a
TARGETS_WEAK = libkubridge_stub_weak.a

kubridge_OBJS = kubridge_kubridge_kuKernelAllocMemBlock.o kubridge_kubridge_kuKernelFlushCaches.o kubridge_kubridge_kuKernelCpuUnrestrictedMemcpy.o kubridge_kubridge_kuKernelMemProtect.o kubridge_kubridge_kuKernelRegisterAbortHandler.o kubridge_kubridge_kuKernelReleaseAbortHandler.o
kubridge_weak_OBJS = kubridge_kubridge_kuKernelAllocMemBlock.wo kubridge_kubridge_kuKernelFlushCaches.wo kubridge_kubridge_kuKernelCpuUnrestrictedMemcpy.wo kubridge_kubridge_kuKernelMemProtect.wo kubridge_kubridge_kuKernelRegisterAbortHandler.wo kubridge_kubridge_kuKernelReleaseAbortHandler.wo
SceKernel_OBJS =
ALL_OBJS=

all: $(TARGETS) $(TARGETS_WEAK)

define LIBRARY_template
 $(1): $$($(1:lib%_stub.a=%)_OBJS)
 ALL_OBJS += $$($(1:lib%_stub.a=%)_OBJS)
endef
define LIBRARY_WEAK_template
 $(1): $$($(1:lib%_stub_weak.a=%)_weak_OBJS)
 ALL_OBJS += $$($(1:lib%_stub_weak.a=%)_weak_OBJS)
endef

$(foreach library,$(TARGETS),$(eval $(call LIBRARY_template,$(library))))
$(foreach library,$(TARGETS_WEAK),$(eval $(call LIBRARY_WEAK_template,$(library))))

install: $(TARGETS) $(TARGETS_WEAK)
	cp $(TARGETS) $(VITASDK)/arm-vita-eabi/lib
	cp $(TARGETS_WEAK) $(VITASDK)/arm-vita-eabi/lib

clean:
	rm -f $(TARGETS) $(TARGETS_WEAK) $(ALL_OBJS)

$(TARGETS) $(TARGETS_WEAK):
	@echo "$?" > $@-objs
	$(AR) cru $@ @$@-objs
	$(RANLIB) $@

%.o: %.S
	$(AS) --defsym GEN_WEAK_EXPORTS=0 $< -o $@

%.wo: %.S
	$(AS) --defsym GEN_WEAK_EXPORTS=1 $< -o $@
