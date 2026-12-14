.. SPDX-FileCopyrightText: Copyright The Zephyr Project Contributors
.. SPDX-License-Identifier: Apache-2.0

Bounded normal notification observation
######################################

This private diagnostic requires ``CONFIG_BTTESTER_NOTIFY_OBSERVATION=y`` (default ``n``),
existing ATT fault controls, one LE connection, and fixed ATT (``CONFIG_BT_EATT=n``).
It selects the default-off, ``CONFIG_BT_TESTING``-gated private host observer. It does **not**
require disabling ``CONFIG_BT_GATT_NOTIFY_MULTIPLE`` or changing its flush interval. The
existing automatic batching, supported-client-features selection, callback/user_data matching,
flush work, single-entry conversion, allocation, queue/retry and CCC behavior remain unchanged.
EATT, broadcast selection and indication TX observation are outside this diagnostic's scope.

Capture is also **runtime off** until CONFIGURE. Compile-enabled images must explicitly declare
``notification-tx-observation-v1`` (30 bytes). Attestation rejects a missing declaration when
compiled in or a false declaration when compiled out; no capability is silently appended.
``notification_observation.conf``, appended after ``att_fault.conf``, only enables the observer
and adds that compile-probe capability. It leaves batching settings alone. This zero-digest dirty
compile probe is not an installable candidate, manifest, contract, installed-image proof or RF
result. A release still requires reviewed pins, a clean two-pass build, and explicit provision.

Version 1 below is the revised, unreleased layout. The former non-batching/34-byte CONFIGURE
layout is not supported. Host consumers must use the current typed header and exact lengths.

Observation and identity
***********************

The ordinary Tester ``SET_VALUE`` and unchanged ``bt_gatt_notify`` remain the stimulus and sender.
A receipt is reserved before validation/copy/APIs. It records requested bytes, local-copy outcome,
CCC association/flag, cached Tester u8 CCC, and managed aggregate u16 CCC. Only the existing
single-subscriber selection supplies count, exact selected peer and per-peer CCC. Gate-skipped
receipts have no valid selected-peer/per-peer-CCC fields. Live-peer metadata is separately copied,
not evidence that selection ran. Wire bytes ``01 00`` are numeric CCC 1, not 0x0100.

The existing RX-owner fault identity reader supplies boot, peer/local identity and connection,
bearer and database epochs without changing a ticket or resource/deadline/retirement state.
Database epoch is the SET_VALUE entry snapshot, before the existing dispatcher's increment after
a successful mutation. Storage can already have changed when later selection/API admission fails;
UPDATED exposes this existing behavior rather than changing it. No extra attribute read callback
or BLE command is used to observe the managed CCC metadata.

Each update gets a nonzero boot-unique u32 cookie. A lexical thread-scoped claim binds that cookie
at the exact normal GATT copy/append to the bytes just copied, actual handle/length, and one-based
entry ordinal. No command is identified by matching payload bytes. In particular, identical values
and values belonging to different observer owners may share one PDU without losing identity.
The claim is consumed once. Sending an older full buffer during a later update cannot claim the
later update's cookie; failed append/admission cannot manufacture a binding for that update.

Both direct notifications and ``gatt_add_nfy_to_buf`` bind through CONFIG-gated private hooks.
The existing ATT metadata retains up to **eight observed cookies per PDU**, separately from the
original GATT function, user_data, attribute count and channel option. Unobserved entries do not
consume cookie slots. Entry count includes all entries, including unobserved ones. Neither the
original metadata-matching predicate nor packet bytes/headroom/grouping are changed.

The real deferred flush may run after the lexical RX scope is gone. The sideband then supplies
its cookies to ATT admission, retries, fixed-channel submission, release and TX observations.
The ATT layer uses opcode 0x1b for a single entry and 0x23 for multiple entries.
Receipts expose the actual final opcode, total entries, tracked count and a shared numeric PDU
sequence. BATCH_APPEND means the automatic/aggregate builder was used, not necessarily that the
final packet contained multiple entries. PDU_SEEN occurs at ATT send, possibly long after BOUND
and API_RETURNED. Existing explicit multi-notify code without an observed lexical scope creates
no observed update identities.

Completion layers
*****************

Do not collapse these observations into a single success enum:

* API errno zero is notification API admission. With automatic batching it can precede ATT send.
* BOUND is the actual copy/append binding, not an ATT/HCI submission.
* PDU_SEEN and ATT_QUEUED identify final PDU observation and ATT FIFO insertion, respectively.
* ``submit_admitted > 0`` is fixed-channel ``bt_l2cap_send_pdu`` FIFO admission. Its last result
  has SUBMIT_RETURNED validity. ``queue_retries/queue_errno`` independently record a channel
  rejection being requeued, including errors before the L2CAP call.
* BUFFER_RELEASED/``buffer_errno`` are deferred host ATT buffer destruction and its metadata
  error, not GATT callback success or HCI completion. An unsent batch dropped during cleanup can
  be released without PDU_SEEN or any TX callback.
* TX_CALLBACK/``tx_errno`` are the **distinct** ``bt_conn_tx_cb_t`` installed through the normal
  fixed-channel L2CAP send. Error zero follows the local connection/HCI completed-packets path;
  errors can also come from local failure/disconnect cleanup. None proves an independently
  observed air packet, link-ACK trace, Central delegate callback, or JS delivery.

The GATT notification function/user_data are never changed to carry observation identity.
All-unobserved PDUs still pass exactly NULL/NULL to normal fixed-channel L2CAP send. Disabling
capture does not strip cookies already attached to in-flight or deferred PDUs.

A synchronous callback or buffer release may precede handler/submission return. Return errors,
counts, flags and timestamps are independent facts. No timeout is added. Disconnect with no TX
callback remains a disconnect and an unobserved completion, not an inferred TX failure. Values
whose copied length is truncated or whose trace was lost are explicitly incomplete.

Bounded lifetime and loss
************************

There are eight recent receipts, eight cookies per ATT metadata vector, and eight bounded TX
sideband groups. No new native connection/channel/buffer references, thread, timer, work item,
workqueue, UART stream or BLE owner is introduced. RX control uses the existing copied command
handoff. Locks protect only bounded metadata, never BLE submission, UART waiting or callbacks.

ATT buffers can retire before their HCI callbacks. Consequently the L2CAP user_data is a separate
boot-unique **numeric PDU token**, not a pointer to native metadata or a recyclable vector. Before
submission its cookie vector is copied into a bounded TX group; the callback claims that exact
token under a short lock, copies the vector locally, retires the group, then fans out outside the
lock. A channel submission rejection removes that group without waiting for a callback and
retains the normal PDU/retry behavior. Buffer release never releases a still-pending TX group.

Loss never rejects, drops, splits, reschedules or retries a BLE packet:

* A ninth observed append still proceeds normally. Its binding receipt has VECTOR loss but no
  invented PDU/TX observation. The first eight cookies remain attached; their final PDU is marked
  partial. Mixed unobserved entries alone are not trace loss.
* Reusing a TX group slot reports GROUP loss for the evicted vector. A late callback for its old
  PDU token increments UNMATCHED only and cannot touch the new group/receipt.
* Receipt eviction likewise cannot redirect an old update cookie to a reused slot.
* Update-cookie and PDU-token u32 sequences never wrap or reset during the boot. Update-cookie
  exhaustion omits new receipts while normal BLE continues. PDU-token exhaustion marks TOKEN loss
  and submits the unchanged PDU without a diagnostic TX callback. Existing old callbacks remain
  valid for their original tokens.
* Counter saturation latches incomplete rather than wrapping. Payloads longer than 20 bytes are
  not rejected: original length, a 20-byte prefix and TRUNCATED/INCOMPLETE are retained.

Loss masks are VECTOR=1, GROUP=2, TOKEN=4. Per-record and query masks are ORed historical facts.
EVICTED, HISTORY_INCOMPLETE and trace-loss state are sticky for the boot, not reset by rotation.
Counters are observations, not native resource counts. UNMATCHED can count per update when a known
PDU fans out to evicted receipts, or once for an unknown PDU callback. TRACE_LOSSES counts loss
observations/affected cookies, including partial-PDU observations, not unique packets. A duplicate
callback after its group was claimed is unmatched, never another success for a current receipt.

Owner rotation without resetting BLE
************************************

CONFIGURE is a compare-and-set of expected boot, **expected current owner and generation**, new
nonzero owner, and enable. Fresh initialization requires zero expected owner and generation 0;
it binds generation 1 and may enable capture. Same-owner enable/disable requires the current
generation and does not increment it.

Changing owner after initialization requires capture already OFF **and** request enable=0. It
increments generation, never clears history/counters/cookies and never touches BLE or existing
vectors/groups. Then the new owner may explicitly enable at the new generation. Thus the normal
sequence is disable current owner, rotate while off, enable new owner; no device reset is needed.
An old owner's disable is rejected after rotation. Even rotating back to the same nonce cannot
revive old controls because generation is checked. Generation cannot wrap: further rotation at
UINT32_MAX returns OWNER_EXHAUSTED, while same-owner enable/disable and callbacks remain available.

Each record's owner and owner generation are immutable. Old deferred/in-flight cookies may still
update only their original retained record, or become unmatched after eviction. READ checks the
**record's** exact owner, not the current control owner, so retained old-owner records remain
readable after rotation. This is correlation/fencing over physically authorized UART, not privacy
authentication. Query/reads are nondestructive and never create a receipt or renew a deadline.

A copied-control handoff failure returns NOT_READY, not a successful configure or a rollback
receipt. Reread QUERY with the same expected identity and preserve the primary transport error.

Wire version 1
**************

Service/index remain **0xff/0xff** using the single existing vendor registration. Vendor opcode
0x20 takes one policy byte (0 one-shot, 1 persistent) and writes the policy for future
restarts. It returns nine bytes on success. Sending the QUERY payload ``01`` to 0x20 would
select persistent advertising. Never probe that opcode for observation support.

With observation enabled, the internal ``tester_supported_commands()`` bitmap for service
0xff is ``02 00 7f 00 0f``. The last byte includes 0x20 through 0x23. The fixture registers
this service separately from Core. Its 0x01 returns image attestation, so generic vendor
Read Supported Commands cannot retrieve this bitmap. Check the attested capability and use
0x23 for QUERY. Older images may reject 0x23 even with the same capability string.

See ``src/btp/btp_notify_observation.h`` for the packed observation layouts and bit values.
Integers are little-endian; signed errors are two's-complement i32; nonce/address bytes are opaque.
Every response begins ``version:u8=1, result:u8``. Nonzero results have exactly two bytes, no body:

0 OK; 1 INVALID; 2 VERSION; 3 NOT_READY; 4 BOOT_MISMATCH; 5 OWNER_MISMATCH; 6 NOT_FOUND;
7 BUSY; 8 STALE_OWNER; 9 OWNER_EXHAUSTED. Wrong lengths/trailing bytes, invalid enable and zero
new owner fail closed. Prove/initialize boot through existing GET_LIMITS or connection setup;
NOT_READY never substitutes a constant nonce. On the nRF52840 DK a cold
GET_LIMITS followed by QUERY runs on the ATT owner queue before GAP
registration. CONFIGURE and READ require a ready Bluetooth host.

* **0x23 QUERY** takes ``version:u8`` (exactly **1 byte**) and returns **156 bytes** on success.
* **0x21 CONFIGURE**: exactly **54 bytes**::

     version:u8, expected_boot[16], expected_current_owner[16],
     expected_owner_generation:u32, new_owner[16], enable:u8

  Success has the same query layout. No clear/reset operation exists.
* **0x22 READ**: exactly **37 bytes**::

     version:u8, expected_boot[16], record_owner[16], sequence:u32

  Success is **259 bytes**: two-byte header plus one **257-byte** record. Zero, future or evicted
  sequences return NOT_FOUND; an existing record with the wrong owner returns OWNER_MISMATCH.

QUERY/CONFIGURE success, including response header::

   version:u8, result:u8, boot[16], current_owner[16], owner_generation:u32,
   enabled:u8, capacity:u8=8, value_max:u8=20, profile:u8,
   batch_flags:u8, flush_ms:u16, trace_capacity:u8=8, tx_group_capacity:u8=8,
   trace_loss:u8, state_flags:u16,
   last_sequence:u32, oldest_sequence:u32, newest_sequence:u32,
   count:u8, counter_count:u8=23, counters[23]:u32

Profile 1 means fixed ATT/one connection without automatic batching; profile 2 means the compiled
nonzero-flush automatic batching path, not a promise that a particular command used it. Batch flag
bits 0--3: MULTIPLE compiled, automatic batching configured (nonzero flush), live peer present,
live peer's normal GATT feature selection enables automatic batching. Security/admission can still
reject an individual command. ``enabled`` is capture enable, separate from these batching facts.
Flush is zero when MULTIPLE is not compiled; no setting is changed by QUERY/CONFIGURE.

State flag bits 0--5: EVICTED, update-cookie EXHAUSTED, HISTORY_INCOMPLETE, COUNTER_SATURATED,
TRACE_LOSS, PDU_EXHAUSTED. Other bits are zero. Oldest/newest are inclusive; sequence fields and
count are zero before the first receipt. Counters in index order::

   RECORDS, UPDATES, UPDATE_ONLY, CALLS, API_OK, API_ERRORS, PDUS, QUEUED,
   ATT_ERRORS, SUBMIT_ATTEMPTS, SUBMIT_OK, SUBMIT_ERRORS, TX_OK, TX_ERRORS,
   RELEASES, DISCONNECTS, EVICTIONS, UNMATCHED, OMITTED, QUEUE_RETRIES,
   BINDINGS, TRACE_LOSSES, OWNER_ROTATIONS

PDUS and completion counters count matched per-update observations, not unique shared PDUs.
UPDATE_ONLY counts successful local copies without a notification API call, including later
selection failure and the existing other-mode branch; it does not claim no other BLE API ran.
DISCONNECTS counts detach observations. First initialization is not OWNER_ROTATIONS.

READ record in exact order, without response header::

   boot[16], owner[16], owner_generation:u32, sequence:u32,
   connection_epoch:u32, bearer_epoch:u32, database_epoch:u32,
   live_local_id:u8, live_peer_present:u8, live_peer[7],
   value_handle:u16, value_length:u16, copied_length:u8, value[20],
   ccc_flags:u8, cached_ccc:u8, aggregate_ccc:u16, per_peer_ccc:u16,
   subscriber_count:u8, selected_local_id:u8, selected_peer[7], decision:u8,
   flags:u32, selection_errno:i32, api_errno:i32, att_errno:i32,
   queue_retries:u32, queue_errno:i32, submit_errno:i32, buffer_errno:i32, tx_errno:i32,
   submit_attempts:u32, submit_admitted:u32, tx_callbacks:u32,
   entry_index:u16, pdu_sequence:u32, pdu_entries:u16, pdu_tracked:u8, pdu_opcode:u8,
   trace_loss:u8, times[12]:u64

``copied_length=min(value_length,20)``; unused value bytes are zero. CCC flags bits 0--5:
ASSOCIATION, CCC_FLAG, MANAGED_VALID, PER_PEER_VALID, COUNT_VALID, SELECTED_PEER. Invalid fields
remain zero, which must not be mistaken for a valid disabled CCC. Decisions 0--8: PENDING,
STORAGE_FAILED, NO_CCC_FLAG, NO_ASSOCIATION, CCC_ZERO, UNSUPPORTED_CCC, NOTIFY_SELECTED,
SELECTION_FAILED, OTHER_MODE. Other-mode is not indication TX evidence.

Record flag bits 0--15 in order::

   UPDATED, API_CALLED, API_RETURNED, PDU_SEEN, ATT_QUEUED, ATT_REJECTED,
   BUFFER_RELEASED, TX_CALLBACK, DISCONNECTED, TRUNCATED, INCOMPLETE,
   PDU_MISMATCH, SUBMIT_RETURNED, BOUND, BATCH_APPEND, TRACE_LOST

Selection errno is valid with COUNT_VALID, API errno with API_RETURNED, ATT errno with
ATT_REJECTED, queue errno with queue_retries>0, submit errno with SUBMIT_RETURNED, buffer errno
with BUFFER_RELEASED, TX errno with TX_CALLBACK. Default zero of an unobserved result is not
success. PDU_MISMATCH means actual bound handle/length/payload prefix mismatched the reserved
receipt; it never alters BLE submission. Entry ordinal is valid with BOUND. PDU fields are valid
with PDU_SEEN; zero PDU sequence with TOKEN loss is explicitly uncorrelatable for HCI completion.
A repeated PDU observation for one update latches incomplete instead of hiding it.

Time indexes 0--11: BEGIN, UPDATE, CALL, RETURN, PDU, QUEUE, SUBMIT, TX, RELEASE, DISCONNECT,
RETRY, BIND. These are device monotonic uptime milliseconds, may be equal, and require the matching
flag/count (BEGIN always valid). Repeated observations retain latest timestamps/errno and expose
counts; no host-wall-clock or remote-delivery meaning is implied.

Validation
**********

``notification_observation/`` is the unit_testing discovery entry and Mac source-inclusion runner.
It includes production Tester/vendor/observer files and verbatim extracted ATT queue/send types
and functions, GATT inner notify builder, append/deferred flush/single-conversion/cleanup functions,
metadata matching, fault identity/STATUS readers, and BTP handler registration, lookup and
supported command encoding. The test checks unique vendor opcodes, lengths and the distinction
between a policy write and a read-only QUERY. Kernel scheduling, mutexes,
GAP advertising state, peer feature state, connection enumeration/allocation and lower transport
are bounded substitutes. The outer notify wrapper substitute asserts unchanged NULL
callback/user_data. Real UUID/address/net-buffer helpers
and actual production wire parsing/encoding execute; there is no duplicated behavioral model or
source-pattern assertion. Only the attestation ELF section name is adapted for Mach-O.

Coverage includes observed/unobserved byte-identical batches, identical/distinct update identities,
lexical scope gone at work flush, single/multiple entries, capacity flush during another call,
resource errors, queued retries, buffer reuse before HCI completion, disconnect cleanup, vector and
TX group overflow, receipt eviction/unknown late callbacks, update/PDU token exhaustion, owner
rotation with old pending data, stale-owner/generation rejection, strict old-record reads and
unchanged fault ticket/six-counter STATUS. These are not real kernel/HCI/controller/RF tests.
The existing Linux/BabbleSim fault execution gates remain separate; ARM compilation does not run them.

From the existing configured environment, configure this directory like ``gatt_value`` with the
host toolchain, explicit checkout/module paths and compile commands; build ``kobj_types_h_target``::

   python tests/bluetooth/tester/notification_observation/run.py \
     --build-dir <ignored-host-build> --sanitize

Linux discovery::

   west twister -p unit_testing -T tests/bluetooth/tester/notification_observation

No runner installs tools/modules, sets up Linux, starts BLE, flashes/resets hardware or attests a
release image. Instrumentation adds bounded CPU/memory overhead; preserving the configured
algorithm is not a claim of zero scheduling perturbation or of passing a new physical RF gate.
