/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Meizu clock acquisition: a retained GMU clock is allowed only with CM3 reset
 * held before firmware frequency requests. Common ABI/readback helpers reused.
 */
#ifndef MEIZU_GPU_POWER_POLICY_H
#define MEIZU_GPU_POWER_POLICY_H
#include "GpuPowerPolicy.h"
/* SM8650: MEMNOC HWCG bit1 allows HALT while idle; GCC SNOC/DVM
 * and GPUCC AHB use BRANCH_HALT_DELAY. See Linux gcc-sm8650.c,
 * gpucc-sm8650.c and clk-branch.c. VOTED branches still check HALT. */
static inline unsigned meizu_gpp_wait_branch(const struct gpp_io *io,
    struct gpp_report *r,unsigned resource,unsigned reg)
{
    unsigned mask=0x80000001u;
    /* OEM GPUCC HAL checks status nibble 0 or 2, irrespective of bit0.
     * The EFI resource callback separately requires IsClockOn success. */
    if(resource==GPP_CXO_CLK || resource==GPP_HUB_CLK || resource==GPP_AHB_CLK || resource==GPP_SMMU_CLK)
        return gpp_wait_register(io,r,reg,0xd0000000u,0);
    if(resource==GPP_AXI_CLK)mask=1u;
    if(resource==GPP_MEMNOC_CLK) {
        if(!gpp_read_value(io,r,reg))return 0;
        if(r->values[reg]&2u)mask=1u;
    }
    if(resource==GPP_DVM_CLK || resource==GPP_AHB_CLK) {
        GPP_U64 status=io->delay(io->cookie,10);
        if(status){gpp_fail(r,GPP_ERR_READ,status);return 0;}
        mask=1u;
    }
    return gpp_wait_register(io,r,reg,mask,1u);
}
static inline unsigned meizu_gpp_prepare(const struct gpp_io *io,struct gpp_report *r)
{
    GPP_U64 status;
    unsigned i;
    static const unsigned branches[]={GPP_CXO_CLK,GPP_AXI_CLK,
        GPP_MEMNOC_CLK,GPP_DVM_CLK,GPP_HUB_CLK,GPP_AHB_CLK,GPP_SMMU_CLK};
    static const unsigned registers[]={GPP_REG_CXO,GPP_REG_AXI,
        GPP_REG_MEMNOC,GPP_REG_DVM,GPP_REG_HUB,GPP_REG_AHB,GPP_REG_SMMU};
    if(!r)return GPP_ERR_ARGUMENT;
    if(!gpp_report_requested(r))return gpp_fail(r,GPP_ERR_REUSED,0);
    if(!io || !io->resolve || !io->acd || !io->resource || !io->read || !io->delay)
        return gpp_fail(r,GPP_ERR_ARGUMENT,0);
    gpp_action(r,GPP_PHASE_RESOLVE,GPP_OP_RESOLVE,GPP_RESOURCE_COUNT);
    status=io->resolve(io->cookie);r->last_firmware_status=status;
    if(status)return gpp_fail(r,GPP_ERR_RESOLVE,status);

    gpp_action(r,GPP_PHASE_CFG,GPP_OP_READ,GPP_CFG);
    if(!gpp_read_value(io,r,GPP_REG_CFG))return r->code;
    /* Inherited config access is never claimed as a confirmed acquisition. */
    if(r->values[GPP_REG_CFG]&1u)r->flags|=GPP_CFG_INHERITED;
    else {
        if(!gpp_enable(io,r,GPP_CFG) || !gpp_wait_register(io,r,GPP_REG_CFG,1,1))return r->code;
        r->confirmed|=1u<<GPP_CFG;
    }
    /* GPUCC is read only after the GCC config-access gate is proven enabled.
     * Refuse a live/transitioning/inconsistent inherited CX before AOP, domain,
     * frequency or GPU branch mutations. No inherited resource is disabled.
     */
    gpp_action(r,GPP_PHASE_INITIAL_CX,GPP_OP_READ,GPP_CX);
    if(!gpp_read_value(io,r,GPP_REG_CX) || !gpp_read_value(io,r,GPP_REG_CX_HW))return r->code;
    if((r->values[GPP_REG_CX]&1u)!=1 || (r->values[GPP_REG_CX_HW]&0x80000000u)) {
        r->operation=GPP_OP_VALIDATE;return gpp_fail(r,GPP_ERR_INITIAL,0);
    }
    gpp_action(r,GPP_PHASE_ACD,GPP_OP_ACD,GPP_ACD);
    r->attempted|=1u<<GPP_ACD;r->retained=1;
    status=io->acd(io->cookie);r->last_firmware_status=status;
    if(status)return gpp_fail(r,GPP_ERR_ACD,status);
    r->confirmed|=1u<<GPP_ACD;r->flags|=GPP_ACD_CONSUMED;

    gpp_action(r,GPP_PHASE_CX,GPP_OP_ENABLE,GPP_CX);
    if(!gpp_enable(io,r,GPP_CX) ||
       !gpp_wait_register(io,r,GPP_REG_CX,1,0) ||
       !gpp_wait_register(io,r,GPP_REG_CX_HW,0x80000000u,0x80000000u))return r->code;
    r->confirmed|=1u<<GPP_CX;

    /* Meizu firmware may retain the GMU clock branch. A branch-enable bit
     * does not prove that CM3 is executing. Establish the CX bus first; only
     * a held CM3 reset permits the following frequency transactions. */
    for(i=0;i<sizeof(branches)/sizeof(branches[0]);i++) {
        /* AHB is a child of HUB_DIV, itself fed by the HUB root. Configure
         * and enable that parent first, not after validating the child.
         * Initial CX was off and is now owned/on. This is a bus rate only;
         * the CM3 clock rate still requires the explicit reset proof below. */
        if(branches[i]==GPP_HUB_CLK) {
            gpp_action(r,GPP_PHASE_HUB_RATE,GPP_OP_SET_RATE,GPP_HUB_RATE);
            if(!gpp_set_rate(io,r,GPP_HUB_RATE,200000000u,GPP_VALUE_HUB_RATE))return r->code;
        }
        gpp_action(r,GPP_PHASE_CLOCKS,GPP_OP_ENABLE,branches[i]);
        if(!gpp_enable(io,r,branches[i]))return r->code;
        /* DDRSS AXI uses vendor BRANCH_HALT_SKIP: enable readback is the
         * supported proof; do not invent an active-toggling guarantee.
         */
        if(!meizu_gpp_wait_branch(io,r,branches[i],registers[i]))return r->code;
        r->confirmed|=1u<<branches[i];
    }
    gpp_action(r,GPP_PHASE_RESET,GPP_OP_READ,GPP_GMU_CLK);
    if(!gpp_read_value(io,r,GPP_REG_GMU))return r->code;
    if(!gpp_read_value(io,r,GPP_REG_SYSRESET))return r->code;
    r->mask=1;r->expected=1;r->flags|=GPP_EXPECTED_VALID|GPP_MASK_VALID;
    if(!(r->values[GPP_REG_SYSRESET]&1)) {
        r->operation=GPP_OP_VALIDATE;return gpp_fail(r,GPP_ERR_RESET,0);
    }
    /* The dedicated GMU/HUB leaves may be inherited enabled. CM3 is held
     * in reset; use the firmware clock provider rather than raw clock writes.
     * Never disable an inherited branch or proceed with released CM3 reset. */
    gpp_action(r,GPP_PHASE_RESET,GPP_OP_READ,GPP_GMU_CLK);
    if(!gpp_read_value(io,r,GPP_REG_SYSRESET))return r->code;
    if(!(r->values[GPP_REG_SYSRESET]&1))return gpp_fail(r,GPP_ERR_RESET,0);
    gpp_action(r,GPP_PHASE_GMU_RATE,GPP_OP_SET_RATE,GPP_GMU_RATE);
    if(!gpp_set_rate(io,r,GPP_GMU_RATE,625000000u,GPP_VALUE_GMU_RATE))return r->code;
    /* Keep the reset proof adjacent to the actual clock-enable transaction. */
    gpp_action(r,GPP_PHASE_RESET,GPP_OP_READ,GPP_GMU_CLK);
    if(!gpp_read_value(io,r,GPP_REG_SYSRESET))return r->code;
    r->mask=1;r->expected=1;r->flags|=GPP_EXPECTED_VALID|GPP_MASK_VALID;
    if(!(r->values[GPP_REG_SYSRESET]&1)) {
        r->operation=GPP_OP_VALIDATE;return gpp_fail(r,GPP_ERR_RESET,0);
    }
    gpp_action(r,GPP_PHASE_CLOCKS,GPP_OP_ENABLE,GPP_GMU_CLK);
    if(!gpp_enable(io,r,GPP_GMU_CLK) ||
       !gpp_wait_register(io,r,GPP_REG_GMU,0xd0000000u,0))return r->code;
    r->confirmed|=1u<<GPP_GMU_CLK;
    gpp_action(r,GPP_PHASE_READY,GPP_OP_READ,GPP_CX);
    if(!gpp_read_value(io,r,GPP_REG_CFG))return r->code;
    if(!(r->values[GPP_REG_CFG]&1)) {
        r->operation=GPP_OP_VALIDATE;return gpp_fail(r,GPP_ERR_INITIAL,0);
    }
    if(!gpp_read_value(io,r,GPP_REG_CX) || !gpp_read_value(io,r,GPP_REG_CX_HW))return r->code;
    if((r->values[GPP_REG_CX]&1) ||
       !(r->values[GPP_REG_CX_HW]&0x80000000u)) {
        r->operation=GPP_OP_VALIDATE;return gpp_fail(r,GPP_ERR_INITIAL,0);
    }
    for(i=0;i<sizeof(branches)/sizeof(branches[0]);i++) {
        r->resource=branches[i];
        if(!meizu_gpp_wait_branch(io,r,branches[i],registers[i]))return r->code;
    }
    r->resource=GPP_GMU_CLK;
    if(!gpp_wait_register(io,r,GPP_REG_GMU,0xd0000000u,0))return r->code;
    gpp_action(r,GPP_PHASE_RESET,GPP_OP_READ,GPP_RESOURCE_COUNT);
    if(!gpp_read_value(io,r,GPP_REG_SYSRESET))return r->code;
    r->mask=1;r->expected=1;
    r->flags|=GPP_EXPECTED_VALID|GPP_MASK_VALID;
    if(!(r->values[GPP_REG_SYSRESET]&1)) {
        r->operation=GPP_OP_VALIDATE;return gpp_fail(r,GPP_ERR_RESET,0);
    }
    r->flags|=GPP_READY;r->phase=GPP_PHASE_DONE;r->operation=GPP_OP_NONE;
    gpp_report_seal(r);return GPP_OK;
}
#endif
