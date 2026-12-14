.. SPDX-FileCopyrightText: Copyright The Zephyr Project Contributors
.. SPDX-License-Identifier: Apache-2.0

Tester GATT attribute regression
################################

``main.c`` includes the complete production ``src/btp_gatt.c`` and exercises
attribute reads, encryption key size updates and attribute enumeration.
``run.py`` extracts the required read helpers and their private PDU structure
verbatim from ``subsys/bluetooth/host/gatt.c`` into the build directory. The
harness uses the production UUID, address, byte-order and net buffer helpers.

The harness substitutes connection key size, peer identity, characteristic
value-handle lookup, database iteration and debug string formatting. Unexpected
CCC writes or tester events abort. The unused kernel pool declaration is
replaced, and unrelated functions are removed by compiler/linker dead stripping.
No Bluetooth stack, kernel, transport, controller or radio is started.

Coverage
********

* Primary 128-bit and secondary 16-bit services, characteristic declarations
  and CEP storage must not be interpreted as ``struct gatt_value``.
* Managed CCC reads return disabled, notify or indicate bytes for the selected
  peer, including an absent peer and no connection. Populated peer storage
  and inherited encrypted/authenticated permissions must not manufacture a
  minimum-key-size error.
* Ordinary values at both array boundaries preserve minimum key sizes 0, 7
  and 16 across unencrypted, encrypted and authenticated read permissions,
  plus encrypted-write-only permissions. With no connection, configured
  minimum sizes still report the expected error with data; with a connection,
  keys 0 through 16 distinguish the reader's early rejection from the getter's
  status override after data was read.
* Foreign attributes with the same read callback and a static service remain
  outside tester ownership. Missing readers, authorization, invalid-length
  ATT errors, non-ATT errors, inconsistent nonempty storage and empty values
  preserve their response semantics. Every value read checks a buffer canary.
* Setting the minimum encryption key size requires a tester value with encrypted
  or authenticated permissions. Managed CCC storage remains unchanged.
* ``GET_ATTRIBUTES`` accepts inclusive, nonzero handle ranges, including a
  single handle. An empty result succeeds with count zero. UUID filtering
  precedes capacity checks. An exact fit succeeds. If another matching entry
  would exceed the BTP payload or count limit, the command returns
  ``BTP_STATUS_FAILED`` with no partial attribute list. Callers can request
  smaller, disjoint handle ranges and combine the successful responses.

The sibling ``notification_observation`` suite covers ``SET_VALUE`` during an
outstanding indication, including the interval between completion and destruction.

This does not test hostile callbacks that write beyond their supplied buffer
or return an oversized positive count. Such callbacks violate the read API;
this getter type-confusion regression does not add a new buffer policy.

Running
*******

Use the configured development environment, not an assumed global Python or
CMake. From a configured west workspace, the Linux Ztest entry is::

   west twister -p unit_testing -T tests/bluetooth/tester/gatt_value

For a checkout outside that workspace, explicitly set ``ZEPHYR_BASE`` to the
checkout under test and supply the existing module paths with
``-DZEPHYR_MODULES=...``. Do not install or update modules implicitly.

The standalone host path reuses the standard ``unit_testing`` configuration,
headers and compiler flags. Configure this directory with::

   cmake -S <this-directory> -B <ignored-build-directory> \
     -DBOARD=unit_testing -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
   cmake --build <ignored-build-directory> --target kobj_types_h_target
   python <this-directory>/run.py --build-dir <ignored-build-directory>

Use ``ZEPHYR_TOOLCHAIN_VARIANT=host`` for that configuration. On macOS this
uses the existing Apple host compiler and Mach-O dead stripping, not Zephyr
simulation. The normal Ztest build cannot run on macOS: its ELF iterable
sections and GNU linker script are unsupported by the Mach-O compiler/linker.
The standalone entry avoids only that test-runner machinery, not production
GATT handler code. The Linux Ztest entry must be validated separately on Linux.

``--sanitize`` enables AddressSanitizer and UndefinedBehaviorSanitizer when
supported by the existing host compiler. ``--tester-source <file>`` selects
a complete baseline or mutation copy of ``btp_gatt.c`` without modifying the
working production file. A baseline can be saved with ``git show
HEAD:tests/bluetooth/tester/src/btp_gatt.c``; it must be from the same checkout.
Neither entry builds or attests a firmware candidate or provides RF evidence.
