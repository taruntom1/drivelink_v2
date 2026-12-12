# OTA (core v13, family 0x09)

OTA uses ordinary core requests/replies, with the core version/sequence/family/
op header and result/detail. Integers are little-endian. There is no separate
OTA protocol version. Time uses v1 and diagnostics use v4. No image is signed or
encrypted: SHA-256 checks integrity, not authenticity.

## Operations

| Op | Request body | Successful reply body |
|---|---|---|
| BEGIN 1 | size u32, SHA-256 32 bytes | next_offset u32 |
| WRITE 2 | offset u32, length u16, bytes[length] | next_offset u32 |
| FINISH 3 | empty | empty |
| ABORT 4 | empty | empty |
| CONFIRM 5 | empty | empty |
| STATUS 6 | empty | 89 bytes, below |

Exact lengths are required. WRITE length is 1..512; size is 1..slot capacity
(4 MiB on F9). An overrun is rejected, never clamped. Response space is checked
before any side effect. All mutations require disarmed, even ABORT/CONFIRM.
STATUS is read-only and works armed and in safe mode. OTA needs no loop or
working module and can repair firmware while the core is in safe mode.

BEGIN starts the inactive slot with IDF sequential erasure. The SHA is over
every byte of the application .bin, including its appended checksum/hash.
Repeating BEGIN with the identical size/hash in Receiving returns the existing
offset without erasing data; a different active transfer returns Busy/OtaActive.
BEGIN refuses pending confirmation and active capture/testgen, a
[link trial](core.md#link-settings-and-trial) (Busy/LinkTrialActive) and a staged
or saved link change (Busy/RebootPending). No uploaded
bytes or handles survive a reset; begin again after reconnect.

WRITE at next_offset appends bytes and advances progress only after success.
A duplicate wholly below next_offset is acknowledged only if its bytes match
flash. It neither writes nor hashes them again. A gap, different duplicate,
partial overlap or write beyond the declared size returns
InvalidArgument/OtaOffset (detail 49) **with next_offset u32 as the error body**.
Fault/OtaBackend (detail 52) carries `error_category u8 | backend_error i32 | stage u8`.
Other rejected commands have empty bodies. Offsets are separate from sequence IDs;
retried requests use fresh ordinary correlation IDs and identical chunk data.

FINISH needs all declared bytes, the expected complete-file SHA, and a valid app
descriptor matching the running MCU and board ID. A missing, invalid or wrong-target
descriptor returns OtaImage and remains Receiving until ABORT. The S3 also runs
ESP-IDF image validation. FINISH prepares the candidate and leaves boot selection untouched.
It does not reboot. Repeating FINISH in Ready succeeds without another write.
Incomplete data returns WrongState; a hash mismatch returns OtaHash and remains
Receiving until ABORT. Backend/IDF image failures enter Error with a diagnostic.

ABORT releases an upload or a prepared Ready image without writing boot
metadata. Idle ABORT is
idempotent. On an unconfirmed running candidate ABORT returns
Busy/OtaPendingConfirm; reset to roll back, or deliberately CONFIRM.
If a commit has already selected another slot, ABORT returns Busy/OtaCommitted
(detail 53); reset rather than attempting to undo the selection.

Use SYSTEM REBOOT after FINISH. After its reply drains, the config caller
selects the prepared candidate and immediately restarts, without another
configuration command. A failed drain leaves Ready unchanged; a failed selection
enters Error, retains the ARM gate and cancels the restart. The reply means
acceptance, not proof of commit or reboot. Query STATUS after an uncertain
outcome; never automatically repeat REBOOT. Other reset paths, including
EXIT_SAFE_MODE, do not commit a prepared image; a physical reset before commit
keeps the confirmed baseline. The new app boots pending confirmation.
The host reconnects, checks GET_INFO/core v13, the running slot, and the MCU,
board ID, `hwcaps` hash and full ELF hash against its uploaded app descriptor,
then sends CONFIRM. If GET_INFO shows `layout_invalid` (flag bit 1) set after
the reboot when it was clear before the upload, automatic confirmation holds
back and requires an explicit user CONFIRM (or a reset to roll back). Firmware
never confirms itself at startup. The next reset without confirmation rolls
back; there is no confirmation timeout. CONFIRM is idempotent on an already
confirmed image. Do not repeat REBOOT merely because its reply was lost: a
second reset of an unconfirmed candidate is itself a rollback request.

## STATUS

The successful body is exactly:

```
state u8 | running_slot u8 | boot_slot u8 | pending_confirm u8
size u32 | next_offset u32 | slot_capacity u32
chunk_bytes u16 | window u8 | error_category u8 | backend_error i32 | stage u8
expected_file_sha256[32] | running_elf_sha256[32]
```

Slots are 0/1, pending_confirm is 0/1. Chunk_bytes is min(512, max_payload-10),
accounting for the request header, offset and length. Window is 1..4,
bounded by the config queue depth. State: Idle 0, Receiving 1, Ready 2, Error 3.
Idle has zero size/offset/digest; pending confirmation is an independent boot
flag. Ready keeps the completed transfer's size/hash/progress until reboot or
ABORT. A service reconstructed with a different selected boot slot reports
Ready even when upload metadata is unavailable; if boot_slot differs from
running_slot, ABORT refuses it as already committed. STATUS remains successful in
Error so the host can see the failure; boot fields after an info failure are
the last known values and must not be trusted to confirm an image.

Stages: None 0, Info 1, Begin 2, Write 3, Read 4, Finish 5, Select 6,
Abort 7, Confirm 8. Non-error state has error/stage zero. Error retains the
portable error category, raw backend error and stage. Categories match
[diagnostics](diag.md). The raw field is an ESP-IDF `esp_err_t` on S3 and -1 natively.
`core.OtaFailed` (0x0107) reports the same stage in arg0 and offset in arg1.

## App descriptor

The first 4,096 bytes contain exactly one complete 88-byte DriveLink descriptor.
The decoder finds it by its eight-byte magic `44 4C 41 50 50 00 0D 0A`, followed by:

```text
format u8 (1) | mcu_kind u8 | board_id u16 | hwcaps_hash u32
firmware_version[32] (NUL-terminated) | build_id[8] | elf_sha256[32]
```

The MCU and board use values from the `hwcaps` registry. The build ID is the
first eight bytes of the ELF SHA-256. GET_INFO renders it as 16 hex characters.
The file SHA, ELF SHA and ESP image digest represent three different byte ranges.
The SDK checks the descriptor and live device identity before upload. A change
to the capability table is allowed when MCU and board ID match. The SDK uses
the advertised slot capacity. On S3 the build stamps the descriptor immediately
after `esp_app_desc_t`, and the ESP and DriveLink fields share the ELF SHA-256.
ESP-IDF remains the authoritative S3 chip and revision validator.

## Safety, recovery and host behavior

ARM returns Busy/OtaActive (47) during Receiving, Ready, Error or uncertain
boot selection, and Busy/OtaPendingConfirm (48) for an unconfirmed running
image. The existing blocks-arm status indication includes the OTA gate.
No timeout clears it. SAVE, REVERT, FACTORY_RESET, layout and PARAM SET mutations
are refused Busy/OtaActive during a transaction, as are new capture ARM and
testgen START. Read-only requests, fast DISARM and explicit REBOOT remain usable.
Backend failure retains the gate until successful ABORT/CONFIRM or reset.

The SDK pipelines at most the advertised window. Every WRITE reply correlates
type/sequence/family/op. Retry only identical chunks, with bounded attempts;
queue Busy/StagingBusy is a no-effect rejection. After a missing reply, STATUS
must describe the same transfer, with progress inside the sent prefix. A
device reset or changed identity aborts recovery. Timed-out IDs are retired
until reconnect; exhausted IDs require reconnect, never unsafe reuse.

Normal CLI upload finishes, reboots, reconnects and confirms only the matching
build. `--upload-only` stops in Ready; `--no-confirm` leaves the booted candidate
pending for a deliberate rollback check. Cancellation before reboot attempts
ABORT; cancellation after reboot leaves the candidate unconfirmed. An uncertain
cleanup reports recovery commands. It never confirms as an error-cleanup step.
An observed Boot invalidating a request sets the host-only `Error::boot_changed`
marker. If it interrupts REBOOT acceptance, the outcome is uncertain; if it
interrupts readiness GET_INFO/STATUS, those reads may restart. The CLI then
verifies the full image identity and slots before confirmation. It never repeats
REBOOT, and other protocol/identity errors remain fatal. No wire format changes.

The library holds this workflow (`drivelink/ota.hpp`): the CLI runs it through
`otaUpdate`, and the GUI runs the same steps on its connection. The GUI sends
CONFIRM automatically only after the identity check of the image it uploaded
("Install without confirming" skips it); an unconfirmed build it did not
install is confirmed only by the user, and a roll back is one explicit REBOOT.

## Partition table and simulator

`firmware/targets/esp32s3/partitions.csv` retains NVS at 0x9000/0x6000. Otadata is at
0xF000/0x2000, phy_init at 0x11000/0x1000, ota_0 at 0x20000/4 MiB and ota_1 at
0x420000/4 MiB. Flash is 16 MiB; rollback is enabled; there is no factory slot.
Initial migration requires UART flashing of bootloader/table/app/initial
otadata without erasing NVS. The first baseline must be verified VALID before
testing OTA. Existing A/B configuration formats are unchanged.

Vdev persists simulated slot identities and checked boot metadata in its state
directory. It runs the real core OTA service but keeps executing the same native
program when a simulated candidate boots. GET_INFO keeps the `-vdev` version
suffix so hardware-only preflights still recognize the simulator. It cannot prove ESP image execution,
eFuse compatibility, cache/flash timing, or physical power-loss behavior.
