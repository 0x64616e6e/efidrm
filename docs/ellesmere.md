# Native AMD Ellesmere display engine

This document fixes the boundary for the first physical GPU driver. The target is
one AMD Ellesmere display function on the lab host. The driver is native FreeBSD
newbus code: it does not use LinuxKPI, Linuxulator, drm-kmod, or GPL/Linux driver
code.

The present milestone is **identification and resource ownership only**. No
physical attach has been run. No register has been read or written, no ROM has
been enabled, and no display timing has changed.

## Read-only host identification

Identified 2026-12-05 without changing PCI configuration or device ownership:

- display function `vgapci0@pci0:1:0:0`, BDF `0000:01:00.0`;
- vendor/device `0x1002:0x6fdf`, revision `0xef`;
- subvendor `0x1002`, subdevice `0x0b31`;
- reported as Polaris 20 XL/XTR, RX 580 2048SP / RX 590 GME;
- ACPI path `\_SB_.PCI0.PEG0.PEGP`;
- function 1 is Ellesmere HDMI audio, `0x1002:0xaaf0`, and is not a test target;
- PCIe 2 legacy endpoint, x16 at 8 GT/s, maximum payload 256 bytes and maximum
  read request 512 bytes;
- power management supports D0/D1/D2/D3 and was in D0;
- MSI supports one 64-bit message; display-function MSI was not shown enabled;
- the capability list includes Resizable BAR, AER, ATS, Page Request, PASID,
  LTR, ARI, and L1 PM substates. Identification did not enable or reconfigure
  any of them.

These capabilities are inventory, not authorization. In particular, Resizable
BAR, ATS, Page Request, PASID, ARI, power-state transitions, and link controls
remain disabled by this milestone.

### BAR inventory

| RID | BAR | Type | Base | Size | Current use |
| --- | --- | --- | --- | --- | --- |
| `0x10` | 0 | prefetchable 64-bit memory | `0xc0000000` | 256 MiB | VRAM; contains the current EFI framebuffer |
| `0x18` | 2 | prefetchable 64-bit memory | `0xd0000000` | 2 MiB | reserved for later identification; not allocated |
| `0x20` | 4 | I/O | `0xe000` | 256 bytes | not used |
| `0x24` | 5 | non-prefetchable 32-bit memory | `0xdfe00000` | 256 KiB | the only future MMIO register window |

The running efidrm instance inherits `hw.efidrm_fb_addr=0xc0000000`, framebuffer
size `0x500000` (5 MiB), and mode 1280x1024x32. Thus the firmware framebuffer is
contained in BAR 0. This physical address association does not permit concurrent
writes by efidrm and a native GPU driver.

## Firmware facts and limits

The expansion ROM was not read. Enabling its ROM BAR would itself require a PCI
configuration write and is outside a read-only pass. Consequently the VBIOS or
ATOM image, firmware table versions, display-engine revision, firmware connector
objects, and firmware command-table details are **unknown**. They must not be
inferred from a marketing name or another board.

No ATOM command interpreter exists in this driver. A later firmware proposal
must separately specify image provenance, bounds checking, table versioning,
command semantics, rollback, and review. Until then there is no ATOM command
execution, VBIOS posting, ROM enabling, GPU reset, or firmware initialization.

## Ownership and hardware substates

The existing HMETA/HOWN/HRC contract remains the outer ownership state machine:
firmware ownership, quiescence, native attachment, GPU-active, and terminal
recovery retain their existing meanings. Ellesmere adds narrower hardware
substates; these do not weaken any outer pre-touch or post-touch rule.

1. **Detached.** `vgapci0` owns the function in the ordinary efidrm boot.
2. **Resource-only.** Exact `1002:6fdf` matching reserves BAR 0 and BAR 5.
   Resources are released on detach. There is no mapping, MMIO access, KMS
   publication, ROM access, capability write, or display-engine touch.
3. **MMIO-read-only.** A separately reviewed milestone may map BAR 5 through
   native `bus_space` and read approved identification registers. Reads must be
   explicitly allowlisted with documented offset, width, stability, and side
   effects. This state still has no GPU initialization or KMS publication.
4. **Display-engine-quiesced.** A later contract must define clock, interrupt,
   scanout, connector, and sequencer state before any write is allowed.
   Pre-touch efidrm/vgapci restoration remains mandatory until the formal point
   of no return.
5. **Active/recovery.** Only a fully specified modeset path may publish native
   KMS and enter HRC `GPU_ACTIVE`. A failure after touch follows terminal
   `RECOVERY`; efidrm must not be remapped over live native device state.

## Register and initialization contract

BAR 5 is the only authorized future register window. After the mapping
milestone, accesses use native FreeBSD `bus_space` 32-bit little-endian reads or
writes with a mapping whose lifetime is tied to the device softc. BAR 0 is VRAM,
not a substitute MMIO window. BAR 2 has no inferred register meaning.

No register offsets are specified by this identification pass. Before the first
MMIO read, a register record must state its exact offset, name, applicable
display-engine revision, reset value if known, read side effects, and source.
Before the first write, the record must additionally define the complete value,
masked fields, reserved-bit handling, required ordering, timeout, failure
recovery, and proof that the access cannot unintentionally reset the device.
Reserved-bit read-modify-write and guessed offsets are prohibited.

Initialization must proceed through separately reviewed milestones:

1. exact PCI identity and resource-only attach;
2. BAR 5 mapping and read-only hardware/firmware identification;
3. display-engine quiescence with bounded polling and pre-touch restoration;
4. connector and EDID discovery, with firmware dependencies made explicit;
5. one output modeset using independently discovered native timings;
6. real vblank/flip completion and only then native KMS/HRC `GPU_ACTIVE`.

A successful resource attach proves newbus ownership and release only. It does
not prove register documentation, display-engine compatibility, connector
support, modesetting, interrupt operation, or production hand-off readiness.

## Resource-only attach test

`driver/ellesmere` defaults to `hw.ellesmere.enable=0`. Module loading snapshots
that tunable into `hw.ellesmere_enable`, which is writable at runtime so the
restore path can suppress native reprobe. Read-only sysctls report successful
attaches, detaches, resource failures, and a status string.

`tools/ellesmere-attach-test.rc` is a disabled-by-default, late-boot test. It
stops the graphical producers, unloads efidrm, detaches only `vgapci0`, loads the
test module, and uses native `devctl attach pci0:1:0:0` only if module loading did
not already attach it. It requires `ellesmere0@pci0:1:0:0`, one attach, zero
failures, `resource-only` status, and the expected BAR resource ranges. Operations
are bounded and the log is root-only.

The restore path disables Ellesmere probing, detaches it, reprobes generic
`vgapci0`, reloads efidrm, and restarts the configured bootscreen/greetd services.
It attempts restoration after test failure too. If restoration fails, greetd is
disabled for that test BE while diagnostics and SSH remain available. The script
does not read or write MMIO and does not invoke `devctl reset`.

One-shot BE `este-ellesmere-rsrc-88c04ff9` is armed with `bectl activate -t`.
Its built and staged `ellesmere.ko` SHA-256 is
`88c04ff967b1a0dea0b61a125cea633dea365c4b99f18068f5fde3e33c6389f6`.
The running BE has no Ellesmere module and remains the persistent default; the
ESP was not changed. Preparing the BE is not an attach result: the test remains
**not physically run** until its actual boot log is captured and reviewed. Stock
UEFI recovery remains independent of the staged module and test service.
