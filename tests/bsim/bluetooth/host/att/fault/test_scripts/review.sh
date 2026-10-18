#!/usr/bin/env bash
# SPDX-FileCopyrightText: Copyright The Zephyr Project Contributors
# SPDX-License-Identifier: Apache-2.0

source "${ZEPHYR_BASE}/tests/bsim/sh_common.source"
verbosity_level=2
exe="bs_${BOARD_TS}_tests_bsim_bluetooth_host_att_fault_prj_conf"

cd "${BSIM_OUT_PATH}/bin" || exit 1
for scenario in evidence stall abort expire resource late uart mismatch_alloc; do
    simulation_id="${BOARD_TS}_att_fault_${scenario}"
    Execute ./bs_2G4_phy_v1 -v=2 -s="${simulation_id}" -D=2 -sim_length=40e6 "$@"
    Execute "./${exe}" -v=2 -s="${simulation_id}" -d=0 \
        -testid="${scenario}_peripheral" -RealEncryption=0
    Execute "./${exe}" -v=2 -s="${simulation_id}" -d=1 \
        -testid="${scenario}_central" -RealEncryption=0
    wait_for_background_jobs
done
