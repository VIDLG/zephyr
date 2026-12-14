.. SPDX-FileCopyrightText: Copyright The Zephyr Project Contributors
.. SPDX-License-Identifier: Apache-2.0

Notification observation regression
##################################

See ``../notification_observation.rst`` for the typed wire, lifetime rules, tested production
paths, host substitutions, compile-only profile and commands. This directory is the canonical
``unit_testing`` discovery entry, with ``run.py`` providing the source-inclusion Mac host runner.
It does not execute the Bluetooth kernel/controller, BabbleSim, or RF.

C wire crossing fixture
***********************

After the ordinary regression passes, ``run.py --wire-fixture <output.json>`` starts the same
standalone executable in a fresh process with ``--wire-fixture``. That mode emits JSON lines
containing the exact packed C command bytes and production vendor handler response bytes, without
Python response builders or a second wire encoder. It uses the existing deterministic uptime,
boot/peer identity, kernel and transport substitutes. Normal regression execution is unchanged.

With the existing configured host build and managed Python environment, from the Zephyr root::

   python tests/bluetooth/tester/notification_observation/run.py \
     --build-dir build-notify-host --sanitize \
     --wire-fixture build-notify-host/notification_observation_c_wire.json
   cmp build-notify-host/notification_observation_c_wire.json \
     ../../fixture/tests/support/rf_lab/notification_observation_c_wire.json

The relative Fixture path above assumes sibling workspace roots under ``projects`` with Zephyr
under ``projects/contrib/zephyr``; otherwise use the actual Fixture root. Configuration and generated
headers must already exist, as described in ``../notification_observation.rst``. No tools/modules
are installed by this command. Keep build output and diagnostic logs in ignored paths.

The JSON envelope records SHA-256 fingerprints of the relevant C implementation, typed wire
header, harness, runner and test profile. It deliberately contains no absolute paths, timestamps
or decoded Python expectations. The fingerprints identify these source contents, including dirty
contents; they are not a clean commit, a complete transitive build manifest, firmware provenance,
an installed-image receipt or RF evidence. Regenerate into an ignored path and compare before
explicitly replacing the reviewed pure sample. Do not hand-edit its wire hex or source hashes.

The 13 samples cover default-off QUERY, initial enable, CCC-zero gate skip, direct synchronous
completion before API return, signed API rejection, deferred batch pending and release before TX,
two identical entries sharing a PDU and a negative TX callback, disable, off-owner rotation,
old-owner READ after rotation and final QUERY. QUERY/CONFIGURE responses are 156 bytes; READ
responses are 259 bytes including their two-byte response header. The routing BTP header is not
part of these payloads.

Fixture's canonical Peripheral unittest discovery consumes the pure JSON from
``tests/support/rf_lab/notification_observation_c_wire.json`` and strictly decodes it with the
production parser. It checks request re-encoding, typed document replay, validity/absence of each
completion layer, batch fanout, owner fencing and rejection of truncated/trailing/identity-drifted
payloads. Run the focused crossing and synthetic codec tests from the Fixture root::

   pixi run --frozen --no-install python -m unittest \
     tests.peripherals.nrf52840.test_notification_observation -q

The JSON is test-only data. Neither live providers nor runners import it or the synthetic sample
builders. Parser agreement with this substituted C host run does not prove actual kernel
scheduling, UART framing, controller/HCI behavior, remote delivery or RF success.
