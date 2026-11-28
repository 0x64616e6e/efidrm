# Native GPU hand-off specification

Status: **specified, not implemented** (2026-11-29). This is a design contract
for a future step. It does not describe a working hand-off and authorizes no
host boot-configuration change.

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
| `D_EFI_QUIESCED` | Metadata and device identity pass HOWN-4 | `D_GPU_ATTACHING` |
| `D_EFI_QUIESCED` | No supported device, or a pre-touch operation fails and efidrm is restored | `D_EFI_ACTIVE` |
| `D_GPU_ATTACHING` | Native modeset and KMS self-test pass; card0 published | `D_GPU_ACTIVE` |
| `D_GPU_ATTACHING` | Any operation after the point of no return fails | `D_RECOVERY` |
| `D_GPU_ACTIVE` | No return to efidrm during the same boot | terminal |

There MUST be one serialization point for requests and state transitions. Two
concurrent requests MUST NOT attach two drivers or destroy shared state. A
second request receives `EBUSY` or `EALREADY`; it does not queue an unbounded
second attach.

### HOWN-3: quiescence is stronger than module unload

Before entering `D_EFI_QUIESCED`, the implementation MUST prove all of the
following:

- the bootscreen has exited and no early-rc producer can issue another SETCRTC
  or PAGE_FLIP;
- VT/efifb or any other console framebuffer writer is quiescent;
- efidrm `open_count` and `prime_count` are zero and no DRM master exists;
- no current framebuffer, pending flip, event producer, or GEM allocation
  remains;
- every VM object returned through `d_mmap_single` has no surviving userspace
  mapping;
- new cdev opens and new scanout requests are refused before the checks begin;
- efidrm's `fb_va` mapping has been removed.

The existing efidrm unload contract intentionally tolerates live GEM mappings.
That is sufficient for the current module lifetime tests but **not sufficient
for native GPU ownership transfer**. Version 1 therefore needs explicit mapping
lifetime accounting or an equivalent proof. `open_count == 0`,
`hw.efidrm_buf_bytes == 0`, and process exit checks are useful observations, but
none alone proves that a stale mapping cannot write after GPU takeover.

Until this accounting exists, the hand-off MUST NOT be marked implemented on
real hardware.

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
  Mode zero is valid when the flag is set. The index has no portable meaning
  after boot and MUST NOT be used as a KMS mode identifier.
- Absence of this metadata item is not an error and changes none of the current
  efidrm behavior. It does prohibit a real native-GPU hand-off in version 1.
- The item does not authorize scanout without a valid `efi_fb` and never
  authorizes efidrm to change real display timings.

A valid refresh MAY be reported as inherited metadata by a future efidrm.
Software MUST NOT invent refresh from resolution, flip rate, or the nominal
60 Hz currently used in `efidrm_kms_init()`. A high refresh becomes selectable
only after a native driver can program real display timings.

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
4. Validate HMETA and the selected PCI function.
5. Record `gpu touch` immediately before the point of no return.
6. Attach the native driver, perform its KMS self-test, and publish card0.
7. Run open/version/resources and a small real scanout/flip test.
8. Record `gpu ready` and only then start greetd.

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

`test/gpufixture` is a future test-only native kmod. It MUST NOT be installed on
the physical host and MUST NOT claim to validate a real GPU driver. It models
ownership, metadata, failure, and userspace ordering in a UEFI bhyve guest.

The fixture:

- accepts a mock PCI identity and compares it with HMETA;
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
| GH-04 | A GEM mapping survives after its fds close | Quiescence refuses despite zero open/PRIME counts; no GPU touch. This is the mandatory stale-mapping regression. |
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

GH-04, GH-09, and GH-10 are release blockers even if all visual scenarios pass.
GH-12 does not assert a real 120 Hz display; real high-refresh verification
belongs to each future hardware driver.

### HTEST-3: common assertions

Where applicable, every scenario checks:

- event ordering from HRC-3;
- exact kldstat and `/dev/dri/card*` ownership at each stage;
- no efidrm opens, PRIME descriptors, GEM allocations, or mappings after native
  takeover;
- no vendor GPU or `allow_with_gpu` override in the fixture;
- no Linux, Linux64, LinuxKPI, drm2, or drm-kmod module;
- clean client, module, and VM teardown;
- VNC pixels for the bootscreen, fixture marker, and πWM stages;
- no new file in `/var/crash`.

All GH-01 through GH-15 MUST pass before any host hand-off installation is
proposed. A real host additionally requires its own temporary boot environment,
a verified stock UEFI/GENERIC recovery choice, and an explicit owner-approved
reboot.

## 7. Implementation sequence

1. Add HMETA producer/consumer layout tests and malformed-input fixtures.
2. Add efidrm open/mapping lifetime accounting and prove GH-03/GH-04.
3. Add the serialized ownership state machine and pre-touch restoration.
4. Add `test/gpufixture` and all negative bhyve scenarios.
5. Add successful fixture KMS presentation and the πWM/greetd scenarios.
6. Implement one real native PCI driver and repeat the suite on its temporary
   host BE before enabling high refresh or additional outputs.

No step is complete from a successful happy-path boot alone: its corresponding
negative scenarios, documentation, and clean teardown are part of the same
commit's acceptance criteria.
