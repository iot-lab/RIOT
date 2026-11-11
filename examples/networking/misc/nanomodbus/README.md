# nanoMODBUS

[Modbus](https://en.wikipedia.org/wiki/Modbus) is a request/response protocol
of industrial automation: a client reads and writes the 16 bit registers and
the 1 bit coils of a server. This example uses
[nanoMODBUS](https://github.com/debevv/nanoMODBUS) (`nanomodbus` package) over
the IPv6 stack of RIOT (GNRC), with Modbus TCP and with Modbus TCP frames over
UDP, one frame per datagram, lighter on a low power network.

Each node is a Modbus server on TCP and UDP port 502:

| Table             | Addresses | Content                                |
|-------------------|-----------|----------------------------------------|
| holding registers | 0 to 15   | read and write, in RAM                 |
| input registers   | 0 and 1   | uptime in seconds, high and low words  |
| coils             | 0 to 7    | read and write, coil 0 drives LED0     |

and the `mb` shell command is a Modbus client:

```
> mb
usage: mb <tcp|udp> <address> read <register> [<count>]   read holding registers
       mb <tcp|udp> <address> write <register> <value>    write a holding register
       mb <tcp|udp> <address> input <register> [<count>]  read input registers
       mb <tcp|udp> <address> coil <coil> [0|1]           read or write a coil
<address>: IPv6 address of the server, fe80::1%6 for a link local address of
interface 6
```

Over TCP, the server handles one connection at a time, and the `mb` command
waits 2 seconds after each request: the TIME_WAIT state of the connection it
closes (`CONFIG_GNRC_TCP_MSL_MS` in the Makefile).

## Two nodes

Flash two nodes with an IEEE 802.15.4 radio, or start two native instances
(see below):

```
make BOARD=nrf52840dk flash term
```

Get the link local address of the first node with `ifconfig`, then query it
from the second node:

```
> mb udp fe80::a46b:dc56:c045:65af write 2 1234
> mb udp fe80::a46b:dc56:c045:65af read 0 4
holding register 0: 0
holding register 1: 0
holding register 2: 1234
holding register 3: 0
> mb tcp fe80::a46b:dc56:c045:65af coil 0 1
> mb tcp fe80::a46b:dc56:c045:65af coil 0
coil 0: 1
> mb udp fe80::a46b:dc56:c045:65af input 0 2
input register 0: 0
input register 1: 23
> mb udp fe80::a46b:dc56:c045:65af read 15 2
mb: modbus exception 2: illegal data address
```

## Native

Two native instances communicate over two tap interfaces bridged together,
see `dist/tools/tapsetup`:

```
sudo dist/tools/tapsetup/tapsetup --create 2
make BOARD=native64 PORT=tap0 term
make BOARD=native64 PORT=tap1 term
```

or over a simulated IEEE 802.15.4 network with `USE_ZEP=1`, through the ZEP
dispatcher of RIOT:

```
make -C dist/tools/zep_dispatch
dist/tools/zep_dispatch/bin/zep_dispatch ::1 17754
make BOARD=native64 USE_ZEP=1 term
```

## From a Linux host

The Modbus TCP clients of Linux query the nodes over IPv6, e.g. `mbpoll` (a
command line client on libmodbus, package `mbpoll` of Debian and Ubuntu).
pymodbus (Python) has Modbus TCP and Modbus over UDP clients.

A native node is reached from the host at its link local address on the tap
interface, e.g. `fe80::e836:91ff:feae:51d4%tap0`. The nodes with a radio are
reached through a border router, e.g. the
[gnrc_border_router](../../gnrc/border_router/README.md) example on a board
with an IEEE 802.15.4 radio, connected to the host: with `make term`, its
`start_network.sh` script gives the prefix `2001:db8::/64` to the nodes, the
address of a node in this prefix is printed by `ifconfig`.

With `mbpoll`, `-0` numbers the registers and the coils from 0 as the server
does, `-1` polls once. Read the holding registers 0 to 3, write the holding
register 2, read the uptime and switch LED0 on:

```
mbpoll -m tcp -a 1 -0 -r 0 -c 4 -1 2001:db8::5846:106e:f2f5:d972
mbpoll -m tcp -a 1 -0 -r 2 2001:db8::5846:106e:f2f5:d972 1234
mbpoll -m tcp -a 1 -0 -t 3 -r 0 -c 2 -1 2001:db8::5846:106e:f2f5:d972
mbpoll -m tcp -a 1 -0 -t 0 -r 0 2001:db8::5846:106e:f2f5:d972 1
```
