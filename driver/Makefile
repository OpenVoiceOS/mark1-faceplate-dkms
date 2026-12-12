# SPDX-License-Identifier: MIT
KDIR ?= /lib/modules/$(shell uname -r)/build

all: modules mark1-faceplate.dtbo

modules: mark1-faceplate.c mark1-audio.c mark1-dsp.h mark1-dsp-coeffs.h mouth-icons.h mouth-anims.h Kbuild
	$(MAKE) -C $(KDIR) M=$(CURDIR) W=1 modules

mark1-faceplate.dtbo: mark1-faceplate-overlay.dts
	dtc -@ -I dts -O dtb -o $@ $<

clean:
	$(MAKE) -C $(KDIR) M=$(CURDIR) clean
	rm -f mark1-faceplate.dtbo

.PHONY: all modules clean
