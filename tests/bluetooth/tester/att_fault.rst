.. SPDX-FileCopyrightText: Copyright The Zephyr Project Contributors
.. SPDX-License-Identifier: Apache-2.0

Fixture ATT fault controls
#########################

This private, default-off test interface requires ``CONFIG_BTTESTER_ATT_FAULT=y``,
``CONFIG_BT_MAX_CONN=1`` and ``CONFIG_BT_EATT=n``. It selects the host-only
``CONFIG_BT_TESTING_ATT_FAULT`` hook and Fixture image attestation. It is not a production API.
The old GATT read-hold commands 0x24--0x27 and semaphore implementation are not supported.
The obsolete read-hold shim harness has been removed.

The separate default-off normal-notification observer is documented in
``notification_observation.rst``. Its vendor commands use 0x21 (CONFIGURE), 0x22 (READ) and
0x23 (QUERY). Opcode 0x20 selects the advertising policy. Observer receipts do not extend a fault
ticket's TX meaning. The observer preserves automatic batching/flush settings and requires an
explicit new image capability; existing fault images and REJECT response hooks do not gain
notification evidence implicitly.

``att_fault.conf`` is a compile-only probe with an explicitly zero digest, not a provisionable
image identity or an installed-image contract. Its eleven-capability declaration is explicit
probe configuration, not an engine requirement. A fixture build must supply its own attested
identity, normalized digest and capabilities; the host enforces the exact fixture family.
The generic encoder accepts 1--16 distinct, nonempty capability names of at most 32 bytes each.

Wire boundary
*************

Vendor service/index are 0xff/0xff. Attestation remains opcode 0x01, schema 1. New commands
use protocol version 2 and a two-byte version/result reply header. Nonzero results have no body.
Integers are little-endian; tickets are encoded field by field, not as padded C structures.

* 0x10: GET_LIMITS, one-byte version request, 61-byte successful reply.
  Fault test images start the ATT owner queue before GAP registration.
  On the nRF52840 DK this permits a cold read of the boot nonce without
  enabling Bluetooth. Entropy failure still returns NOT_READY.
* 0x11: ARM_WRITE, 62-byte common header followed by two length-prefixed values.
* 0x12: ARM_CCC, exactly 66 bytes: common header followed by before/requested little-endian
  u16 values. Any exact requested u16 is admissible, including no-op, mode changes and reserved
  bits, provided the managed target/prestate match. Commit delegates success or rejection to
  the normal managed CCC path; scenario selection belongs to the host.
* 0x13: RESOLVE, version + 55-byte ticket + decision (1 commit, 2 reject) + optional ATT error
  code byte when rejecting (valid standard/application/common profile error codes; defaults to
  0x0e unlikely error).
* 0x14: ABORT, version + ticket.
* 0x15: STATUS, version + ticket; successful reply is at most 834 bytes (102 + 3 * 244).
* 0x16: ARM_READ, common header followed by before_length:u8 + before bytes.

Operations are 1=response write, 2=managed CCC write, 3=read; supported-operation bits are 0--2.
Engine flags use only bit 0 (quarantined) and bit 2 (busy); bit 1 is reserved and always zero.
ARM/RESOLVE/ABORT successful replies are 58 bytes. Values are at most 244 bytes (and ARM_WRITE
permits expected values longer than the current stored value up to 244 bytes). ARM budgets
are 100--10,000 ms; held budgets are 100--40,000 ms. Resolution and retirement bounds are
2,000 ms and 5,000 ms. STATUS does not renew deadlines and can read the exact retained receipt
after disconnect. A newer ARM replaces that receipt. Retained tickets never authorize mutations
of a retired connection.

Ownership and response semantics
********************************

ACL receive, admission, resolution and database controls run on the Bluetooth RX workqueue.
RX copies the matching request before dispatching any target attribute callback and immediately
returns to the receive loop. ARM reserves an ATT response buffer with ``K_NO_WAIT``. The
resolver uses ``perform_write`` or the normal ``read_cb``/``att_chan_read`` permission and
callback path, with the reserved buffer also used for error replies. Managed CCC callbacks are
not wrapped or replaced. Each Tester CCC descriptor owns an independent managed configuration.
Snapshots read known Tester value/managed CCC metadata, never arbitrary read callbacks.

The engine pins both ATT context and channel storage, separately from its connection reference.
Detach logically invalidates the slot; reset/released defer slab reclamation until resolver,
reserved buffer, TX completion and copied evidence have drained. Generation checks are not used
as a substitute for pins. Stuck ownership is quarantined, not freed or silently rearmed.

Fixed-channel L2CAP FIFO admission is the response ordering point. It is distinct from buffer
destruction and the connection TX completion callback. The latter is a local stack/controller
fact, not proof of Central application delivery. A second Request while the original reply is
outstanding fails closed without executing its callback or sending another response. Once the
reply is answer-ordered, normal next requests may proceed while observers still drain. Conflict
traffic and send failures request a single nonblocking HCI disconnect; rejected or missing HCI
completion leaves the attached owner pinned and eventually quarantined.

All Tester replies and events, including asynchronous GATT client completions, are copied to
one eight-entry bounded UART handoff. Only its TX thread waits for UART. A frame waiting for
UART still counts as pending evidence. Overflow is latched once as infrastructure failure;
repeated observation cannot restart retirement or keep the RX queue runnable. Quarantine is
irreversible, including when late drain finally allows safe resource reclamation.

A command is published before calling its handler. Dispatch and response-copy ownership are
tracked separately: an inline native callback cannot recycle a still-dispatching command, and
handler return cannot recycle a reply still being copied. One delayed client command is allowed;
synchronous fault/local controls and GAP disconnect remain available alongside it. The v2
frontend has three command buffers (RX, delayed client, control), not an unbounded command queue.
Server/database and other GAP mutations remain rejected while the fault engine is busy.

Unused ARM cancellation or expiry stops traffic interception immediately, even while its buffer
is draining. Only a live ARM or a captured, not-answer-ordered Request owns the conflict window.
Resource failure after resolution adds infrastructure/disconnect facts without replacing its
winner or commit outcome. Retirement checks the absolute deadline before cleanup readiness, so
an owner delayed beyond that deadline cannot report rearmable late cleanup.

Validation boundary
*******************

``tests/bsim/bluetooth/host/att/fault`` drives real peer ATT requests through the live host:
write and CCC commit/reject (including no-op, 1/2 mode changes, reserved-bit values and a
normal managed callback rejection), read commit, disconnect while read is held, retained receipt and
stale mutation rejection, a second outstanding Request, and a normal queued read while the old
system-workqueue TX observer is intentionally delayed. These are Linux/BabbleSim tests; an ARM
Tester build does not execute them or prove scheduling/RF behavior.

Additional required fault-injection coverage includes exact deadline boundaries, exhausted
response resources, temporary/permanent send failure, missing/late TX completion across detach,
connection/channel reuse, UART saturation past retirement, and quarantine/no-rearm. Neither a
successful compile nor wire parsing alone establishes these lifecycle properties.

Review regressions and ARM compile check
=======================================

The same peer-test translation unit includes regressions for sticky evidence failure and missing
disconnect completion, unused ARM abort/expiry followed by a real Write Command, exhausted real
ATT response storage after commit, delayed resolver dispatch past retirement, and production
Tester write/read callbacks with the real UART mutex locked. The UART regression also checks
inline response ownership, copied reply bytes/order, command-buffer recycling and saturation
past the retirement deadline. It initializes the production Tester on a 1 KiB stack with UART
blocked, submits a maximum-size frame from interrupt context, and checks eight queued frames
plus one in-flight slab block. Overflow and oversized input must not grow pending ownership;
after drain, all nine blocks must be reusable without clearing quarantine. A test-only pause
before dequeue also leaves one free block beside a full queue, checking allocation rollback
on repeated queue-put failures separately from slab exhaustion.

``CONFIG_BT_TESTING_ATT_FAULT_REGRESSION`` is a separate default-off child of the host hook.
It enables only test scheduling/transport injection and Tester transport entry points. It must
not be enabled in a provisionable image. The nRF52840 DK ``arm_compile`` scenario compiles and
links all peer roles and the production Tester/ATT code; its ARM adapter has no working
backchannel or verdict and never invokes a role. This is a compile check, not a bsim execution.
Linux/POSIX builds use the actual BabbleSim backchannel and testcase framework.

``tests/bluetooth/tester/attestation`` exercises the production attestation encoder with the
fault controls enabled and unrelated one-/two-capability declarations. It checks exact encoded
names, the 32-byte boundary, and empty/duplicate/oversized name rejection without replacing the
encoder. ARM builds compile these assertions but do not execute them.

An uncaptured mismatched first Write Request is also tested with HCI command allocation
injected to fail without changing the native CONNECTED state. Later real Write Requests,
Read Requests and target Write Commands are sent before and after quarantine. The test waits
for their actual ATT RX counters, verifies that no target callback or response attempt occurs,
and confirms that the first client write remains pending until explicit peer teardown.
The failed/disconnect-requested isolation gate precedes unused-ARM handling; only a genuine
unused ABORT/EXPIRE can relinquish that handling, not mismatch/resource/protocol failure.
