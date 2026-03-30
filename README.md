# com2tcp

This is a Windows application which shares a serial port as a TCP
server.

This effort is unrelated to similar projects which may operate under the
same name.  (I did not discover them until I was ready to publish this.)

## Usage

    com2tcp.exe -list

This will probe for serial ports using QueryDosDevice(), and print their names
to stdout.

    com2tcp.exe -device <dev> -config baud=115200 -tcp <port>

This will open the device (eg. "COM1") and listen on a TCP port.

For serial port initialization values for the `-config` string consult Microsoft documentation for [BuildCommDCB][1].

[1]: https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-buildcommdcba

    com2tcp.exe -device <dev> -config baud=115200 -pemfile <cert.pem> -tls <port>

Similar to above, but using TLS.  The PEM file must contain the certificate,
including any intermediate certs, and a private key.

You may specify -tcp or -tls multiple times to listen on multiple ports.

You may customize serial port parameters using:

    com2tcp.exe -device <dev> -config <config string> ...


## Building

This project relies on some of my other submodules, which includes a Makefile
based build system.

It expects msys-git and a Windows port of GNU make on PATH.

Assuming that is set up, you can try the following from a command prompt:

    > git submodule update --init
    > make

The scripts should be able to find Visual C++ tooling.
