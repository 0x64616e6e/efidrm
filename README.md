# efidrm

A native FreeBSD KMS driver for the EFI framebuffer — one fixed mode,
dumb buffers, legacy KMS — so a Wayland compositor (πWM) can draw on any
UEFI machine with **no GPU vendor driver, no drm-kmod, no LinuxKPI, no
linuxulator, and no drm2** (the in-base DRM core deprecated with
`gone_in(16)`).

Status: **step 1** — `/dev/dri/cardN` answers the identity ioctls and
exposes the full mode-object model (connector, encoder, CRTC, plane,
one fixed mode, DPMS property). See [docs/design.md](docs/design.md)
for the design and the step plan, [docs/flip-events.md](docs/flip-events.md)
for the event semantics wlroots requires.

## Development

[docs/PLAN.md](docs/PLAN.md) is the living development plan and the
source of truth for status. **The rule:** every step lands as its own
commit with docs updated in the same commit — PLAN.md (status,
findings), design.md (decisions, contract), README (build/run). A step
is done when the commit says what was verified and the docs say what
was learned.

## Build

Needs the kernel source tree (`/usr/src/sys`) matching the running
kernel, and libdrm for the test client (`pkg install libdrm`).

```sh
make -C kmod              # builds kmod/efidrm.ko
make -C test              # builds test/efidrm-test
make -C test/modetest     # builds test/modetest/modetest (vendored from libdrm)
```

## Run

```sh
sudo kldload kmod/efidrm.ko     # or: kldload /home/dann/code/efidrm/kmod/efidrm.ko
dmesg | tail                    # "efidrm: EFI framebuffer ... ready"
./test/efidrm-test /dev/dri/card1   # card0 is amdgpu here; efidrm takes the next free cardN
./test/modetest/modetest -M efidrm -c -e -p   # dump connector/encoder/CRTC/plane
./test/modetest/modetest -M efidrm -w 1:DPMS:3 # DPMS off (stored, not yet acted on)
sudo kldunload efidrm
```

The test client opens the node through libdrm and checks the driver
name, the capability table and the two client-cap answers wlroots'
startup depends on (UNIVERSAL_PLANES accepted, ATOMIC rejected).
modetest is the real KMS client for steps 1–3.

## Layout

```
kmod/efidrm_abi.h    the vendored DRM uapi + layout constraints (read first)
kmod/efidrm.c        module glue, cdev, EFI fb probe
kmod/efidrm_ioctl.c  ioctl dispatch (identity surface)
kmod/efidrm_kms.c    mode objects, GET*/SETPROPERTY ioctls, DPMS
test/efidrm-test.c   ~50-line libdrm smoke test
test/modetest/       modetest, vendored from libdrm 2.4.134 (MIT)
docs/                PLAN.md (living plan), design.md, flip-events.md
```

License: BSD-2-Clause.
