# PS2 build environment for devlink.irx and the EE programs:
#   docker build -t psxdevlink-ps2 sdk/ps2
#   docker run --rm -v "$PWD":/work -w /work/sdk/ps2 psxdevlink-ps2 make
FROM ps2dev/ps2dev:latest
RUN apk add --no-cache make bash git
