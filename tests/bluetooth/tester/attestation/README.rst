.. SPDX-License-Identifier: Apache-2.0
.. SPDX-FileCopyrightText: Copyright The Zephyr Project Contributors

Attestation encoder tests
########################

Both profiles compile ``src/main.c`` and the production
``tests/bluetooth/tester/src/btp_fixture_attestation.c`` from ``ZEPHYR_BASE``.
The test captures the vendor table with the observer disabled. It checks that
advertising policy (0x20) is registered and observation (0x21--0x23) is absent.
The registered attestation handler runs with GAP stubs that fail the test if called.
When using a test directory outside the source checkout, set ``ZEPHYR_BASE``
to the checkout that owns the production sources and build system.

Profiles
********

* ``bluetooth.tester.attestation.*`` without ``.unit.`` uses ``prj.conf`` and
  the normal Zephyr application target. ``BTTESTER_ATT_FAULT`` and
  ``BT_TESTING_ATT_FAULT`` remain enabled. The test invokes only the read-only
  attestation handler; it does not exercise the registered fault commands,
  ATT operations, radio, transport, or hardware. An ARM build alone is a
  compile/link gate, not a runtime result.
* ``bluetooth.tester.attestation.unit.*`` uses ``unit.conf`` by default on
  ``unit_testing`` and the standard Ztest ``testbinary`` target. Bluetooth
  Kconfig declarations are enabled for the BTP headers, but no Bluetooth
  stack or kernel sources are linked. The standard Ztest header is
  force-included as in the existing Bluetooth host unit tests. Both fault
  options are disabled: a passing unit test would prove encoder behavior
  only, not fault-enabled integration.

The six variants share their overrides between profiles:

* ``generic``: two distinct capability names.
* ``single``: one capability, with the unused second name empty.
* ``boundary``: a 32-byte second name.
* ``empty``: an empty active name, expected to fail encoding.
* ``duplicate``: duplicate active names, expected to fail encoding.
* ``oversize``: a 33-byte name, expected to fail encoding.

Successful responses are checked for ordered TLV boundaries and exact
capability count, lengths and bytes. Invalid responses must fail without
publishing a payload length. Every variant checks the response-budget
canary. The generic profile is not tied to a particular firmware capability
list or count of eleven.

Host support
************

The local ``doc/develop/test/ztest.rst`` unit-testing documentation supports
Linux hosts only. ``unit_testing`` is not ``native_sim`` and does not boot
Zephyr. Its Ztest iterable sections, production attestation digest section
and GNU linker script require an ELF-compatible host environment; selecting
this board does not provide macOS Mach-O support. The unit scenarios must not
be described as having run merely because CMake configuration succeeds.
