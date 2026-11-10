include ../Makefile.pkg_common

USEPKG += nanomodbus
USEMODULE += embunit
USEMODULE += nanomodbus_tcp
# only built, testing it needs a UART connection
USEMODULE += nanomodbus_uart
USEMODULE += nanomodbus_udp
USEMODULE += ztimer_msec

# the client and the servers communicate over the IPv6 loopback address, no
# network interface is needed
USEMODULE += gnrc_ipv6
USEMODULE += gnrc_sock_tcp
USEMODULE += gnrc_sock_udp
USEMODULE += gnrc_tcp
USEMODULE += gnrc_udp

# one receive buffer for the listening server, one for the client
CFLAGS += -DCONFIG_GNRC_TCP_RCV_BUFFERS=2
# don't wait 2 x 30 s in TIME_WAIT when the client closes the connection
CFLAGS += -DCONFIG_GNRC_TCP_MSL_MS=100

include $(RIOTBASE)/Makefile.include
