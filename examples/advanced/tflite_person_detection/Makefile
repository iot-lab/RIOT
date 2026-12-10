# name of your application
APPLICATION = tflite_person_detection

# If no BOARD is found in the environment, use this default:
BOARD ?= nrf52840dk

# This has to be the absolute path to the RIOT base directory:
RIOTBASE ?= $(CURDIR)/../../..

USEPKG += tflite-micro

# The images are read from stdin, the inference duration is measured with
# ztimer
USEMODULE += stdin
USEMODULE += ztimer_usec

# The inference runs in the main thread: the reference kernels use almost all
# of the default stack on Cortex-M (measured on an nRF5340), give it more room
CFLAGS += -DTHREAD_STACKSIZE_MAIN=\(2*THREAD_STACKSIZE_LARGE\)

# The person detection model is used directly from the tflite-micro package:
# it is copied in the application directory to be embedded as a blob
MODEL = person_detect.tflite
MODEL_SRC = $(PKGDIRBASE)/tflite-micro/tensorflow/lite/micro/models/$(MODEL)
BLOBS += $(MODEL)
APPDEPS += $(CURDIR)/$(MODEL)

# Comment this out to disable code in RIOT that does safety checking
# which is not needed in a production environment but helps in the
# development process:
DEVELHELP ?= 1

# Change this to 0 show compiler invocation lines by default:
QUIET ?= 1

include $(RIOTBASE)/Makefile.include

$(CURDIR)/$(MODEL): | pkg-prepare
	$(Q)cp $(MODEL_SRC) $@
