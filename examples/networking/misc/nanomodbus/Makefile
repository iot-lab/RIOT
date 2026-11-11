APPLICATION = nanomodbus

# If no BOARD is found in the environment, use this default:
BOARD ?= nrf52840dk

# This has to be the absolute path to the RIOT base directory:
RIOTBASE ?= $(CURDIR)/../../../..

USEPKG += nanomodbus
# Modbus TCP, and Modbus TCP frames over UDP
USEMODULE += nanomodbus_tcp
USEMODULE += nanomodbus_udp

# IPv6 over the network interfaces of the board (6LoWPAN over IEEE 802.15.4,
# Ethernet...)
USEMODULE += auto_init_gnrc_netif
USEMODULE += gnrc_ipv6_default
USEMODULE += gnrc_icmpv6_echo
USEMODULE += gnrc_sock_tcp
USEMODULE += gnrc_sock_udp
USEMODULE += gnrc_tcp
USEMODULE += gnrc_udp
USEMODULE += sock_util

# native: the tap interface of netdev_default, or a simulated IEEE 802.15.4
# radio with USE_ZEP=1 (dist/tools/zep_dispatch)
USE_ZEP ?= 0
ifeq (1,$(USE_ZEP))
  USEMODULE += netdev
  USEMODULE += socket_zep
else
  USEMODULE += netdev_default
endif

USEMODULE += shell
USEMODULE += shell_cmds_default
USEMODULE += ps
USEMODULE += ztimer_msec

# GNRC TCP: one receive buffer per connection, the connection of the server
# and the one of the mb command
CFLAGS += -DCONFIG_GNRC_TCP_RCV_BUFFERS=2
# the side that closes a TCP connection first, the mb command, waits
# 2 x CONFIG_GNRC_TCP_MSL_MS in TIME_WAIT, 2 x 30 s by default: 2 x 1 s
CFLAGS += -DCONFIG_GNRC_TCP_MSL_MS=1000

# Comment this out to disable code in RIOT that does safety checking
# which is not needed in a production environment but helps in the
# development process:
DEVELHELP ?= 1

# Change this to 0 show compiler invocation lines by default:
QUIET ?= 1

include $(RIOTBASE)/Makefile.include

# Set a custom channel and PAN ID if needed (DEFAULT_CHANNEL, DEFAULT_PAN_ID)
include $(RIOTMAKE)/default-radio-settings.inc.mk
