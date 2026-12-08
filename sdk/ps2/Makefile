# PS2 DevLink: devlink.irx, libdevlink.a, the loader and the TTY test.
#   docker build -t psxdevlink-ps2 sdk/ps2
#   docker run --rm -v "$PWD":/work -w /work/sdk/ps2 psxdevlink-ps2 make
all:
	$(MAKE) -C iop
	$(MAKE) -C ee
	$(MAKE) -C loader
	$(MAKE) -C examples/ttytest

clean:
	$(MAKE) -C iop clean
	$(MAKE) -C ee clean
	$(MAKE) -C loader clean
	$(MAKE) -C examples/ttytest clean
