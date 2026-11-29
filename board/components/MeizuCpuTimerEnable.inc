#if defined(SWEET)
#include "MeizuCpuTimer.h"
uint64_t meizu_cntkctl_before[8],meizu_cntkctl_after[8];
#endif

static void
_enable_timebase_event_stream(uint32_t bit_index)
{
	uint64_t cntkctl; /* One wants to use 32 bits, but "mrs" prefers it this way */

	if (bit_index >= 16) {
		panic("%s: invalid bit index (%u)", __FUNCTION__, bit_index);
	}

	__asm__ volatile ("mrs	%0, CNTKCTL_EL1" : "=r"(cntkctl));

#if defined(SWEET)
 unsigned meizu_cpu=0;
 if(ml_get_topology_info()->num_cpus)meizu_cpu=ml_get_cpu_number_local();
 if(meizu_cpu<8)meizu_cntkctl_before[meizu_cpu]=cntkctl;
 cntkctl=meizuCpuEventControl(cntkctl,bit_index);
#else
	cntkctl |= (bit_index << CNTKCTL_EL1_EVENTI_SHIFT);
#endif
	cntkctl |= CNTKCTL_EL1_EVNTEN;
	cntkctl |= CNTKCTL_EL1_EVENTDIR; /* 1->0; why not? */

	/*
	 * If the SOC supports it (and it isn't broken), enable
	 * EL0 access to the timebase registers.
	 */
	if (user_timebase_type() != USER_TIMEBASE_NONE) {
		cntkctl |= (CNTKCTL_EL1_PL0PCTEN | CNTKCTL_EL1_PL0VCTEN);
	}

	__builtin_arm_wsr64("CNTKCTL_EL1", cntkctl);
	__builtin_arm_isb(ISB_SY);
#if defined(SWEET)
 if(meizu_cpu<8)meizu_cntkctl_after[meizu_cpu]=__builtin_arm_rsr64("CNTKCTL_EL1");
#endif
}

