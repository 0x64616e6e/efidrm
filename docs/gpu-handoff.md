# Native GPU hand-off specification

Status: **guest ownership contract and native bhyve PCI reference implemented;
Ellesmere physical display-engine driver started** (originally specified
2026-11-29; revised 2026-12-05). Physical GPU display timing, vblank and host
hand-off remain future work. No host boot-configuration change is authorized.

The keywords MUST, MUST NOT, SHOULD, and MAY are normative. Requirements use
HOWN (ownership), HMETA (loader metadata), HRC (early userspace), and HTEST
(the fake-driver acceptance suite).

## 1. Purpose and non-goals

The normal target boot is:

```text
UEFI GOP → loader/bootscreen → efidrm → native FreeBSD GPU driver
         → greetd → πWM
```

efidrm supplies a fixed-mode firmware-framebuffer display while no native GPU
driver owns the hardware. A supported native GPU driver takes over once, before
greetd starts, and supplies real mode setting, vblank, hotplug, and eventually
acceleration. The userspace KMS ABI remains native FreeBSD and contains no
LinuxKPI, Linuxulator, drm2, drm-kmod, or GPL/Linux driver code.

This is the architectural counterpart of Windows' boot-display-to-WDDM
transition: the full display driver takes ownership before the ordinary desktop,
rather than an arbitrary DWM session being migrated between drivers. It is not
an API copy of WDDM.

Non-goals for version 1:

- replacing efidrm underneath a running πWM session;
- preserving Wayland clients across a compositor or kernel-driver replacement;
- moving a live DRM fd, GEM handle, mapping, or event queue between drivers;
- guaranteeing a flicker-free transition or preserving the firmware mode;
- loading efidrm and a vendor GPU driver as concurrent scanout owners;
- selecting a higher refresh rate through GOP or efidrm;
- supporting multiple boot GPUs or non-PCI display devices.

A single mode change and a short blank interval are acceptable during initial
implementation. Preserving the current mode is a later optimization.

## 2. Ownership model

### HOWN-1: one scanout owner

There MUST be exactly one kernel display-ownership state for the boot display.
At no time may two components write the firmware framebuffer or program the
same GPU as independent owners. The states are:

```text
D_FIRMWARE
D_EFI_ACTIVE
D_QUIESCING
D_EFI_QUIESCED
D_GPU_ATTACHING
D_GPU_ACTIVE
D_RECOVERY
```

`D_FIRMWARE` precedes kernel efidrm initialization. `D_EFI_ACTIVE` is the
current efidrm behavior. `D_GPU_ACTIVE` means the native driver's KMS device is
ready for userspace. `D_RECOVERY` means a native driver touched hardware but did
not produce a usable KMS device; automatic efidrm restoration is forbidden in
this state.

### HOWN-2: legal transitions

| From | Event and required guard | To |
| --- | --- | --- |
| `D_FIRMWARE` | Valid `efi_fb`; efidrm initializes and owns the framebuffer | `D_EFI_ACTIVE` |
| `D_EFI_ACTIVE` | No supported native GPU is selected; ordinary boot continues | `D_EFI_ACTIVE` |
| `D_EFI_ACTIVE` | Hand-off requested | `D_QUIESCING` |
| `D_QUIESCING` | All HOWN-3 checks pass; framebuffer unmapped; new opens refused | `D_EFI_QUIESCED` |
| `D_QUIESCING` | A client or console owner remains, or quiescence fails | `D_EFI_ACTIVE` |
| `D_EFI_QUIESCED` | Metadata, exact device identity, and BAR containment pass HOWN-4/HOWN-6 | `D_GPU_ATTACHING` |
| `D_EFI_QUIESCED` | No supported device, or a pre-touch operation fails and efidrm is restored | `D_EFI_ACTIVE` |
| `D_GPU_ATTACHING` | Native modeset and KMS self-test pass; card0 published | `D_GPU_ACTIVE` |
| `D_GPU_ATTACHING` | Any operation after the point of no return fails | `D_RECOVERY` |
| `D_GPU_ACTIVE` | No return to efidrm during the same boot | terminal |

There MUST be one serialization point for requests and state transitions. Two
concurrent requests MUST NOT attach two drivers or destroy shared state. A
second request receives `EBUSY` or `EALREADY`; it does not queue an unbounded
second attach.

### HOWN-3: quiescence separates clients from display ownership

Before entering `D_EFI_QUIESCED`, the implementation MUST prove all of the
following:

- the bootscreen has exited and no early-rc producer can issue another SETCRTC
  or PAGE_FLIP;
- VT/efifb or any other console framebuffer writer is quiescent;
- efidrm `open_count` and `prime_count` are zero and no DRM master exists;
- no current framebuffer, pending flip, event producer, or driver-owned GEM
  allocation remains;
- new cdev opens, new mappings, and new scanout requests are refused before the
  checks begin;
- efidrm's `fb_va` firmware-framebuffer mapping has been removed.

A userspace GEM mapping is not a firmware-framebuffer mapping. efidrm's
`d_mmap_single` exposes only a buffer's system-RAM VM object; it never exposes
`fb_va` or a PCI BAR. After the cdev is withdrawn and all driver-owned references
are dropped, a surviving userspace mapping is detached anonymous memory. It
cannot issue an ioctl, invoke module code, or write the firmware framebuffer.
Such a mapping MAY survive quiescence and native GPU takeover without new
mapping-lifetime accounting. The implementation MUST NOT weaken the zero-open,
zero-PRIME, zero-driver-allocation, or `fb_va` removal requirements.

The existing GEM tests already establish that mappings can outlive fds and
module unload as ordinary memory. GH-04 must additionally prove their isolation
from native scanout. Until that isolation and every other HOWN-3 check pass, the
hand-off MUST NOT be marked implemented on real hardware.

### HOWN-4: device association and the point of no return

The native driver MUST attach only to the PCI function identified by valid
HMETA metadata. Missing, malformed, or nonmatching identity leaves the system on
efidrm. A multi-GPU heuristic, a vendor-ID-only match, and "the first AMD GPU"
are not valid substitutes.

Read-only PCI enumeration MAY happen before the point of no return. The point of
no return is the first GPU register write, reset, command submission, display
timing change, or other operation that can alter GPU/display state. It MUST be
recorded before that operation, and the state must already be
`D_GPU_ATTACHING`.

A native KMS cdev MUST NOT be published before the driver can serve its basic
open/version/resources contract. On success it takes card0 only after efidrm's
cdev has been withdrawn; on failure it leaves no half-usable cdev behind.

### HOWN-5: failure and fallback

Before the point of no return, a failed hand-off MAY return to `D_EFI_ACTIVE`.
It must first restore the framebuffer mapping, cdev, and a successful efidrm
smoke test. If restoration fails, the result is `D_RECOVERY`, not an assumed
working fallback.

After the point of no return:

- efidrm MUST NOT remap or write the firmware framebuffer;
- `hw.efidrm.allow_with_gpu=1` MUST NOT be used to bypass this rule;
- greetd MUST NOT start against a missing or unverified native device;
- diagnostics MUST remain available through the message buffer, persistent
  logs, serial console, or an explicitly native recovery display path.

There is no `D_GPU_ACTIVE → D_EFI_ACTIVE` transition in version 1.

### HOWN-6: framebuffer and PCI BAR validation

Boot-GPU identity alone does not prove ownership of the framebuffer memory.
Before the point of no return, both the loader producer and the native consumer
MUST validate the framebuffer range against the selected PCI function:

- `efi_fb.fb_addr` and `fb_size` are nonzero and their half-open range
  `[fb_addr, fb_addr + fb_size)` is computed without overflow;
- the complete range is contained in one enabled memory BAR of the exact
  HMETA-selected function, not merely overlaps it;
- an I/O BAR, expansion-ROM BAR, another PCI function, or a vendor-ID match is
  not accepted;
- a firmware framebuffer in system memory or outside the selected function's
  memory BARs is unsupported in version 1 and produces `KEEP_EFI`;
- the kernel consumer repeats the check using FreeBSD's native PCI device and
  resource view rather than trusting the loader's conclusion.

The loader MAY use read-only `EFI_PCI_IO_PROTOCOL.GetBarAttributes` for its
check. This adds no field to HMETA and does not authorize a mode change. BAR
validation supplements, rather than replaces, exact device association.

`fb_va` and every other CPU mapping of the firmware framebuffer MUST be removed
before the native driver can program or reallocate the containing BAR. A native
driver MUST NOT write through the inherited CPU framebuffer mapping under any
failure path. After native takeover, only the native driver owns that BAR.

## 3. Loader metadata ABI

### HMETA-1: relationship to `efi_fb`

The existing `MODINFOMD_EFI_FB` payload and `struct efi_fb` remain unchanged and
remain authoritative for framebuffer address, size, geometry, stride, and color
masks. A new optional metadata item adds only boot-GPU identity and mode facts
that GOP can actually supply.

This is a loader-to-FreeBSD-kernel contract, not a DRM userspace ABI. It MUST NOT
be added to `efidrm_abi.h`, and it changes no DRM ioctl number.

The initial implementation targets amd64. The fixed-width layout is suitable
for other FreeBSD architectures, but a consumer must accept it only after the
magic, version, size, flags, and architecture-specific device identity have been
validated.

### HMETA-2: metadata identifiers

```c
#define MODINFOMD_ESTE_BOOTGPU       0x4553
#define ESTE_BOOTGPU_MAGIC           0x45534750u
#define ESTE_BOOTGPU_VERSION         1u
#define ESTE_BOOTGPU_V1_SIZE         32u

#define ESTE_BOOTGPU_F_PCI_ID        0x00000001u
#define ESTE_BOOTGPU_F_REFRESH       0x00000002u
#define ESTE_BOOTGPU_F_GOP_MODE      0x00000004u
#define ESTE_BOOTGPU_F_KNOWN         0x00000007u
```

A producer uses `file_addmetadata()` with the raw `MODINFOMD_ESTE_BOOTGPU`
ID and without `MODINFOMD_NOCOPY`. A consumer finds the copied kernel item by
calling `preload_search_info()` with `MODINFO_METADATA |
MODINFOMD_ESTE_BOOTGPU`. `0x4553` is an Este-local metadata ID, not an upstream
FreeBSD assignment. The magic and strict validation are mandatory collision
protection. Upstreaming requires choosing an upstream-assigned ID or formally
reserving this one; silently moving it into a FreeBSD MD header is not enough.

### HMETA-3: version-1 layout

```c
struct este_bootgpu_v1 {
	uint32_t	magic;           /* ESTE_BOOTGPU_MAGIC */
	uint16_t	version;         /* ESTE_BOOTGPU_VERSION */
	uint16_t	size;            /* total item size, >= 32 */
	uint32_t	flags;           /* ESTE_BOOTGPU_F_* */
	uint16_t	pci_segment;
	uint8_t		pci_bus;
	uint8_t		pci_device;      /* 0..31 when PCI_ID is set */
	uint8_t		pci_function;    /* 0..7 when PCI_ID is set */
	uint8_t		reserved0;       /* zero */
	uint16_t	reserved1;       /* zero */
	uint32_t	refresh_millihz; /* 0 when REFRESH is clear */
	uint32_t	gop_mode;        /* firmware-local mode number */
	uint32_t	reserved2;       /* zero */
};
```

Layout constraints:

| Field | Offset | Size |
| --- | ---: | ---: |
| `magic` | 0 | 4 |
| `version` | 4 | 2 |
| `size` | 6 | 2 |
| `flags` | 8 | 4 |
| `pci_segment` | 12 | 2 |
| `pci_bus` | 14 | 1 |
| `pci_device` | 15 | 1 |
| `pci_function` | 16 | 1 |
| `reserved0` | 17 | 1 |
| `reserved1` | 18 | 2 |
| `refresh_millihz` | 20 | 4 |
| `gop_mode` | 24 | 4 |
| `reserved2` | 28 | 4 |
| **Total** | | **32** |

All fields have fixed width and natural alignment. There are no pointers,
bitfields, enums, flexible arrays, packing pragmas, or implicit 64-bit padding.
The representation uses native FreeBSD endianness, like `efi_fb`; it is not a
network or cross-kernel serialization format. `_Static_assert`s MUST pin every
offset and the 32-byte prefix size in both producer and consumer tests.

Version-1 producers set `size = 32` and all reserved bytes to zero. Consumers
accept version 1 with `size >= 32`, validate the prefix, and ignore trailing
bytes. Consumers reject an unknown version, `size < 32`, nonzero reserved bytes
in the prefix, or unknown flag bits. A future incompatible change increments
`version`.

### HMETA-4: field semantics and validation

- `F_PCI_ID` means segment/bus/device/function came from the GOP device path.
  Device must be at most 31 and function at most 7. Without this flag those
  fields are zero and no native takeover is authorized.
- `F_REFRESH` means firmware supplied a trustworthy current refresh in
  milli-hertz (120000 means 120 Hz). The value must be nonzero. Without the
  flag the value is zero and refresh is unknown.
- `F_GOP_MODE` means `gop_mode` contains the firmware-local GOP mode index.
  Mode zero is valid when the flag is set. Without the flag the value is zero.
  The index has no portable meaning after boot and MUST NOT be used as a KMS
  mode identifier.
- Absence of this metadata item is not an error and changes none of the current
  efidrm behavior. It does prohibit a real native-GPU hand-off in version 1.
- The item does not authorize scanout without a valid `efi_fb` and never
  authorizes efidrm to change real display timings.

A valid refresh MAY be reported as inherited metadata by a future efidrm.
Software MUST NOT invent refresh from resolution, flip rate, or the nominal
60 Hz currently used in `efidrm_kms_init()`. A high refresh becomes selectable
only after a native driver can program real display timings.

### HMETA-5: exact GOP-to-PCI producer algorithm

The producer MUST use the same GOP handle whose selected mode and framebuffer
were used to construct `efi_fb`. In the FreeBSD EFI loader this is the cached
`gop_handle`, not an arbitrary handle returned by a later `LocateHandle` search.

For version 1, setting `F_PCI_ID` requires this exact sequence:

1. Open `EFI_PCI_IO_PROTOCOL` on that `gop_handle` with the existing
   `pciio_guid`. A protocol-open failure leaves `F_PCI_ID` clear.
2. Call that protocol instance's `GetLocation()` and obtain segment, bus,
   device, and function from the same instance.
3. Check that segment fits `uint16_t`, bus fits `uint8_t`, device is at most 31,
   and function is at most 7. Any other value is malformed and leaves
   `F_PCI_ID` clear.
4. Perform the read-only framebuffer/BAR containment check required by HOWN-6.
   A failure prohibits takeover but does not invalidate an otherwise exact PCI
   location.
5. Store the location after steps 1–3 pass, zero every unused field and reserved
   byte, and attach the metadata without `MODINFOMD_NOCOPY`.

A failed BAR check does not change the meaning of an otherwise valid PCI
location, but it MUST prevent native takeover and result in `KEEP_EFI`. The
producer MAY still publish the identity for diagnostics with a clear hand-off
reason; consumers MUST NOT treat publication as authorization.

Version 1 MUST NOT search other GOP handles, select the first PCI display
function, compare only vendor/device IDs, or infer a parent PCI device by walking
an unspecified device path. If firmware exposes GOP and PCI I/O on different
handles, the item remains without `F_PCI_ID` and the boot stays on efidrm. A
future version may define and test a deterministic device-path traversal rule.
This conservative fallback is intentional: unsupported topology is preferable
to touching the wrong GPU.

The kernel consumer maps segment/bus/device/function to the exact native
FreeBSD PCI function and repeats HOWN-6 before `D_GPU_ATTACHING` can touch the
hardware. It MUST reject a missing function, a different firmware identity, or
a changed BAR layout before the point of no return.

### HMETA-6: GOP capability is not native GPU capability

HMETA describes the inherited firmware framebuffer and its identifying facts;
it is not a display-mode database. The GOP mode index, current width/height in
`efi_fb`, nominal efidrm refresh, and any mode list used by the loader MUST NOT
cap or filter the native driver's hardware mode discovery.

After successful ownership transfer, a native driver obtains usable modes from
its actual display engine, connector, link training, and display discovery. It
MUST validate each mode against the native hardware rather than interpreting
`gop_mode` as a KMS identifier or treating firmware's largest GOP mode as the
panel's maximum.

For example, a host whose firmware advertises only 640x480, 800x600, 1024x768,
and 1280x1024 remains limited to 1280x1024 while efidrm owns scanout. That fact
MUST NOT prevent a native driver from selecting 3840x2160 after takeover when
the GPU, link, and display support it. Conversely, the existence of a native
mode list does not authorize hand-off without valid identity, BAR containment,
and quiescence.

## 4. Early-rc protocol

### HRC-1: placement

The hand-off runs after ordinary early-rc work and before the display stage
that starts greetd. The current bootscreen continues to own efidrm scanout
until hand-off begins. Its existing CRTC-replacement rule remains the normal
πWM hand-off when no native GPU transition is requested; it is not a substitute
for HOWN quiescence.

### HRC-2: bounded procedure

A native `gpu-handoff` step MUST perform, in order:

1. Serialize the request and record `handoff begin`.
2. Refuse new efidrm opens and stop the bootscreen and every efidrm client.
3. Prove HOWN-3 quiescence, withdraw efidrm's cdev, and unmap the framebuffer.
4. Validate HMETA and the exact HMETA-5 PCI function.
5. Repeat HOWN-6 framebuffer/BAR validation through native FreeBSD PCI state.
6. Record `gpu touch` immediately before the point of no return.
7. Attach the native driver, perform its KMS self-test, and publish card0.
8. Run open/version/resources and a small real scanout/flip test.
9. Record `gpu ready` and only then start greetd.

The procedure and every retry MUST be bounded. A missing GPU, unsupported PCI
identity, or explicit administrator choice produces `KEEP_EFI`; the current
efidrm-to-πWM boot then continues without entering `D_QUIESCING`.

### HRC-3: result contract

The step returns one of:

- `GPU_ACTIVE`: native card0 passed its self-test; greetd may use it.
- `KEEP_EFI`: no transition was attempted, or a pre-touch failure restored and
  revalidated efidrm; greetd may use efidrm.
- `RECOVERY`: no verified display owner exists; greetd must not start.

A `BUSY` outcome is not permission to kill arbitrary desktop processes. During
early boot it may cause a bounded retry or a deliberate `KEEP_EFI` decision with
the reason logged. Any live-session hand-off remains outside version 1.

Required event order on success is:

```text
handoff begin
efi quiesced
gpu touch
gpu ready
greetd start
```

No `gpu touch` event may appear without a preceding `efi quiesced`, and no
`greetd start` may appear after `gpu failed` without a successful
`efi restored` event.

### HRC-4: versioned event/result artifacts

The native early-`rc` service writes `/var/run/gpu-handoff/events.log` and a
separate `/var/run/gpu-handoff/result`. The event log is UTF-8 text with one
record per line:

```text
HRC1 <decimal-sequence> <event> [<detail>]
```

Sequence numbers start at one and increase by exactly one with no gaps. Event
names are `handoff_begin`, `efi_quiesced`, `gpu_touch`, `gpu_ready`, `gpu_failed`,
`efi_restored`, and `greetd_start`; they correspond respectively to the display
forms in HRC-3. Details are diagnostic and do not affect ordering validation.
The result file contains exactly `GPU_ACTIVE`, `KEEP_EFI`, or `RECOVERY`.

Protocol invariants are:

- `handoff_begin` is first and unique;
- `efi_quiesced` precedes every `gpu_touch` and `gpu_ready`;
- `efi_restored` after `gpu_touch` is forbidden;
- `greetd_start` requires a preceding `gpu_ready` or `efi_restored`;
- `GPU_ACTIVE` requires `gpu_ready` and `greetd_start`;
- `KEEP_EFI` requires `greetd_start`, no `gpu_touch`, and either `efi_restored`
  or no attempted quiescence;
- `RECOVERY` requires `gpu_failed` and forbids `gpu_ready`, `greetd_start`, and
  post-touch `efi_restored`.

The service is disabled by default. A missing driver or a pre-touch failure
produces `KEEP_EFI`, restarts bootscreen when necessary, and starts greetd. A
post-touch failure or missing native KMS device after touch produces `RECOVERY`
and disables greetd until administrator recovery. The `GPU_ACTIVE` branch MUST
verify native card0 and its probe before emitting `gpu_ready`; a framebuffer-only
fixture is not sufficient. `tools/check-gpu-handoff.py` validates these artifacts
in the guest acceptance suite.

## 5. Native-driver userspace contract

The first native driver SHOULD implement the existing small legacy-KMS subset
needed by πWM, so the compositor needs no hand-off-specific branch. Unlike
efidrm, its mode objects, timings, vblank events, and flip completions MUST
represent real hardware state.

The driver MUST NOT report immediate fake vblank completion after it advertises
hardware vblank support. It MAY initially support one connector and dumb-buffer
scanout, but high refresh, hotplug, and multiple outputs belong to the native
modesetting implementation rather than to the hand-off protocol.

## 6. Fake-driver bhyve acceptance suite

### HTEST-1: fixture

`test/gpufixture` is a test-only native kmod. It MUST NOT be installed on
the physical host and MUST NOT claim to validate a real GPU driver. The complete
fixture models ownership, metadata, failure, and userspace ordering in a UEFI
bhyve guest; the current vertical slice implements only the subset recorded in
`PLAN.md`.

The fixture:

- accepts a mock PCI identity and compares it with HMETA;
- models exact-handle PCI I/O absence and configurable memory-BAR containment,
  including outside, straddling, and overflowing framebuffer ranges;
- records read-only probe, quiescence checks, point of no return, cdev
  publication, close, and unload;
- can fail before or after the simulated point of no return;
- never writes real GPU registers;
- after a successful transition exposes a small native KMS test device capable
  of presenting a distinct VNC-visible frame through the already quiesced EFI
  framebuffer;
- supports a real πWM startup when the scenario requires it, or the scenario
  explicitly limits its assertion to the smaller KMS probe;
- leaves event logs and sysctls sufficient to prove ordering and state.

Fault injection must be selectable per fresh guest, at least as
`success`, `fail-before-touch`, and `fail-after-touch`. Every scenario starts
from a clean VM or snapshot. The suite records `/var/crash` before and after and
fails on a new dump, an unclean module unload, a leaked card0, or an event-order
violation.

### HTEST-2: scenarios

| ID | Scenario | Required result |
| --- | --- | --- |
| GH-01 | No native fixture loaded | Current efidrm/bootscreen/πWM boot is unchanged. |
| GH-02 | Successful transition | Exact event order; bootscreen and old cdev are gone; one native card0; fixture frame is visible; πWM starts only after `gpu ready`. |
| GH-03 | An efidrm cdev is open | No touch or unmap; request is busy and efidrm still works. Closing permits a later successful retry. |
| GH-04 | A GEM mapping survives after its fds close | Quiescence refuses if any open/PRIME/driver reference remains; otherwise the detached mapping MAY survive. After takeover it stays readable/writable as RAM, writes do not change native or EFI scanout, and no efidrm module code runs. This is the mandatory mapping-isolation regression. |
| GH-05 | Bootscreen or console writer remains active | Hand-off refuses before unmapping or touching hardware; no frame corruption. |
| GH-06 | HMETA is absent | `KEEP_EFI`, no native attach, ordinary πWM on efidrm. |
| GH-07 | PCI identity does not match the fixture | No attach, no touch, `KEEP_EFI`; no first-device fallback. |
| GH-08 | Fixture fails before touch | efidrm is restored, its smoke test passes, `KEEP_EFI`; a later success is possible. |
| GH-09 | Fixture fails after touch | `RECOVERY`; no efidrm remap, no greetd, no card0, persistent reason, no panic. |
| GH-10 | Two hand-off requests race | One transition only; the loser gets `EBUSY`/`EALREADY`; no double free or duplicate cdev. |
| GH-11 | A new open races quiescence | It fails `EBUSY`; counters remain correct; close/retry does not wedge later unloads. |
| GH-12 | Valid 120000 milli-Hz metadata | Fixture reports 120 Hz as inherited metadata only; no physical mode change is claimed. |
| GH-13 | Refresh flag with zero, unknown flags, bad magic/version/size, bad device/function, or nonzero reserved bytes | Item is rejected atomically; `KEEP_EFI`, no attach. Each malformed case is a subtest. |
| GH-14 | Shutdown or reboot after GH-02 and again after GH-09 | No stale ownership survives, no assertion/panic, and the next boot begins in `D_FIRMWARE`. |
| GH-15 | GH-02 followed by normal logout/login | Native card0 permissions and the existing no-VT session path work; no seatd/Linux compatibility dependency appears. |
| GH-16 | The exact GOP handle has no PCI I/O protocol | `F_PCI_ID` is absent, no other GPU is selected, no attach or touch occurs, and the result is `KEEP_EFI`. |
| GH-17 | Framebuffer outside a memory BAR, straddling BARs, overflowing its range calculation, or assigned to another function | Producer and consumer reject the applicable cases before touch; `KEEP_EFI` after verified efidrm restoration, with no native BAR mapping or programming. Each case is a subtest. |
| GH-18 | Fixture GOP modes stop below a distinct native test mode | The native fixture is not clamped by GOP's list or mode index. It discovers its test mode independently; no claim about physical 4K support is made. |

GH-04, GH-09, GH-10, and GH-17 are release blockers even if all visual scenarios
pass.
GH-12 does not assert a real 120 Hz display; real high-refresh verification
belongs to each future hardware driver.

**Current metadata-level coverage (2026-12-05).** The exact-handle producer,
strict parser and native BAR query pass normal, forced-no-PCI, and
forced-outside-BAR boots with ordinary efidrm/πWM continuation. These exercise
the identity and range portions of GH-16/GH-17 only. There is no ownership
request, formal `KEEP_EFI` result, restoration state machine, or native attach,
so neither full HTEST scenario is marked complete. The 31 standalone malformed
input/range checks and exact build hashes are recorded in `PLAN.md`.

**Current ownership-core coverage (2026-12-05).** A sleeping-lock serialized
request path implements active, quiescing, quiesced, attaching, gpu-active, and
recovery states; rejects opens/mappings during quiescence; requires zero
opens/PRIME/master/driver allocations; withdraws card0; unmaps `fb_va`;
revalidates HMETA/BAR containment; and restores card0 plus the framebuffer after
a pre-touch failure. GH-03 (9 checks), GH-04 (17 checks, including `/dev/mem`
pixel isolation), GH-08 (7 checks, a complete efidrm smoke test, and a 3-check
later success), GH-09 (6 checks), GH-10 (6 checks with eight racers), and GH-11
(14 checks with a deterministic quiescing window) pass in separate full-boot
guests. Their native fixture frames were visually reviewed.

The early-`rc` service and HRC1 artifacts additionally pass no-driver and
pre-touch `KEEP_EFI` boots with normal πWM, plus a post-touch `RECOVERY` boot
with no greetd/πWM and no efidrm restoration. The recovery frame was reviewed.
A root-only quiescing delay used by GH-11 defaults to zero.

Native KMS cdev publication and πWM on the fixture are now implemented. A
separately linked, symbol-prefixed `gpufixture` KMS instance publishes card0 only
after successful touch. The native probe verifies its driver identity, PRIME dumb
buffers, SETCRTC red, PAGE_FLIP blue, a flip event, and three real pixels at each
stage. GH-02 and a full HRC1 `GPU_ACTIVE` boot pass with the exact event order and
a clean πWM greeter. GH-03 (11 checks), GH-04 (17 checks), and GH-09 (6 checks)
pass again after native publication.

Additional fixture scenarios now pass: GH-05 uses the real bootscreen writer and
proves refusal, writer survival, fd teardown, and retry (11 checks); GH-12 carries
120000 milli-Hz metadata with unchanged 1920x1080 timing; GH-18 selects a native
1600x900 mode absent from GOP, with explicit firmware-stride pixel checks;
GH-14 shuts down and reboots to fresh efidrm after GPU_ACTIVE, independent-mode
GPU_ACTIVE, and RECOVERY; GH-15 runs two sequential unprivileged πWM sessions on
native card0 and reviews both captures. GH-13's malformed matrix remains covered
by the 31 standalone checks.

The native `bhyvefb` newbus PCI driver now passes the same contract against the
actual bhyve display function. It validates HMETA BDF and searches all memory
BARs for framebuffer containment, detaches vgapci after efidrm quiescence,
reprobes with native priority, allocates/maps the matching BAR, and publishes its
own prefixed KMS/card0. Injected reprobe failure before touch restores generic
vgapci and efidrm; post-touch failure stays in recovery with bhyvefb attached and
no card0. PCI success and native 1600x900 modes pass the real probe, GPU_ACTIVE,
πWM, unprivileged sessions, and fresh vgapci/efidrm reboots. The final full-menu
suite passes with `bhyvefb_status=kms-ready` and one newbus attempt.

Full GH-16/GH-17 ownership variants now pass as real HRC requests. Missing PCI
identity, forced outside-BAR validation, and validly encoded wrong-function
metadata all record one efidrm quiescence, make zero bhyvefb/newbus attempts,
restore vgapci/efidrm, emit `efi_quiesced,gpu_failed,efi_restored,greetd_start`,
return `KEEP_EFI`, and reach πWM. The wrong-function run includes the complete
menu/profile suite. Pure range tests continue to cover straddling and overflow
subcases. `hw.efidrm_handoff_quiesces` lets HRC report quiescence independently
of driver attach attempts.

Physical GPU register programming, real display timing/vblank, and production
host hand-off remain open. `driver/ellesmere` starts the physical AMD Polaris 20
path with exact `1002:6fdf` identity and disabled-by-default BAR 0 VRAM/BAR 5
MMIO resource ownership. Its read-only host identification, explicit firmware
unknowns, hardware substates, and staged register contract are in
[ellesmere.md](ellesmere.md). One-shot BE `este-ellesmere-rsrc-88c04ff9` contains
only a resource-only attach/restore test and has not booted. No physical attach
or MMIO access has occurred; no production host hand-off is authorized.

### HTEST-3: common assertions

Where applicable, every scenario checks:

- event ordering from HRC-3;
- exact kldstat and `/dev/dri/card*` ownership at each stage;
- no efidrm opens, PRIME descriptors, driver-owned GEM allocations, or new
  mappings after native takeover; a GH-04 detached mapping may survive only as
  system RAM and MUST NOT alias the EFI framebuffer or a PCI BAR;
- no vendor GPU or `allow_with_gpu` override in the fixture;
- no Linux, Linux64, LinuxKPI, drm2, or drm-kmod module;
- clean client, module, and VM teardown;
- VNC pixels for the bootscreen, fixture marker, and πWM stages;
- no new file in `/var/crash`.

All GH-01 through GH-18 MUST pass before any host hand-off installation is
proposed. A real host additionally requires its own temporary boot environment,
a verified stock UEFI/GENERIC recovery choice, and an explicit owner-approved
reboot.

## 7. Implementation sequence

1. Add HMETA producer/consumer layout tests and malformed-input fixtures.
2. Implement the exact-handle HMETA-5 PCI producer and HOWN-6 BAR validation;
   prove GH-16/GH-17 without touching hardware.
3. Add efidrm client quiescence and detached-GEM isolation; prove GH-03/GH-04
   without introducing userspace mapping-lifetime accounting.
4. Add the serialized ownership state machine and pre-touch restoration.
5. Add `test/gpufixture` and all negative bhyve scenarios.
6. Add successful fixture KMS presentation and the πWM/greetd scenarios.
7. Implement one real native PCI driver, prove GOP-independent native mode
   discovery, and repeat the suite on its temporary host BE before enabling
   high refresh or additional outputs.

No step is complete from a successful happy-path boot alone: its corresponding
negative scenarios, documentation, and clean teardown are part of the same
commit's acceptance criteria.
