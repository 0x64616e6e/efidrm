# efidrm

A native FreeBSD KMS driver for the EFI framebuffer — one fixed mode,
dumb buffers, legacy KMS — so a Wayland compositor (πWM) can draw on any
UEFI machine with **no GPU vendor driver, no drm-kmod, no LinuxKPI, no
linuxulator, and no drm2** (the in-base DRM core deprecated with
`gone_in(16)`).

Status: **step 0** — `/dev/dri/cardN` exists and answers the identity
ioctls. See [docs/design.md](docs/design.md) for the design and the
step plan, [docs/flip-events.md](docs/flip-events.md) for the event
semantics wlroots requires.

## Build

Needs the kernel source tree (`/usr/src/sys`) matching the running
kernel, and libdrm for the test client (`pkg install libdrm`).

```sh
make -C kmod          # builds kmod/efidrm.ko
make -C test          # builds test/efidrm-test
```

## Run

```sh
sudo kldload kmod/efidrm.ko     # or: kldload /home/dann/code/efidrm/kmod/efidrm.ko
dmesg | tail                    # "efidrm: EFI framebuffer ... ready"
./test/efidrm-test /dev/dri/card1   # card0 is amdgpu here; efidrm takes the next free cardN
sudo kldunload efidrm
```

The test client opens the node through libdrm and checks the driver
name, the capability table and the two client-cap answers wlroots'
startup depends on (UNIVERSAL_PLANES accepted, ATOMIC rejected).

## Layout

```
kmod/efidrm_abi.h    the vendored DRM uapi + layout constraints (read first)
kmod/efidrm.c        module glue, cdev, EFI fb probe
kmod/efidrm_ioctl.c  ioctl dispatch (step 0: identity surface)
test/efidrm-test.c   ~50-line libdrm smoke test
docs/                design.md, flip-events.md
```

License: BSD-2-Clause.
