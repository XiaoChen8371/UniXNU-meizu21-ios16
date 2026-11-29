/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Meizu OEM signed ZAP loader policy. No allocation, cleanup, CPU
 * page-table operation, GPU mode packet, TRUST write, or general firmware API.
 *
 * OnePlus modules453d kgsl_util.c:108-175 + kernel d763 qcom_scm.c:723-831;
 * pinned Linux21a7 mdt_loader.c:231-295,336-439. Exact source/reservation
 * evidence is in native/gpu/zap-load-source-plan.json. Meizu assets are pinned by prepare-zap-assets.py and zap-assets.json.
 */
#ifndef MEIZU_GPU_ZAP_LOAD_H
#define MEIZU_GPU_ZAP_LOAD_H
#include <stdint.h>
#include "GpuPasProbe.h"
#include "MeizuZapAssets.h"

enum { MZL_PHASE_NONE,MZL_PHASE_QUALIFY,MZL_PHASE_METADATA,MZL_PHASE_PUBLISH,
 MZL_PHASE_INIT,MZL_PHASE_MEM_SETUP,MZL_PHASE_COPY,MZL_PHASE_AUTH,MZL_PHASE_DONE };
enum { MZL_OK,MZL_ARGUMENT,MZL_ALREADY_STARTED,MZL_QUALIFICATION,MZL_GUARD,
 MZL_ASSETS,MZL_METADATA,MZL_PUBLISH,MZL_SCM,MZL_SECURE_RESULT,MZL_COPY };
#define MZL_RESERVATION_BASE UINT64_C(0x9b09a000)
enum { MZL_PAS_ID=13,MZL_RESERVATION_BYTES=0x2000,MZL_LOAD_SPAN=0x1000,
 MZL_METADATA_CAPACITY=0x1000,MZL_METADATA_BYTES=4044,MZL_SEGMENT_BYTES=1072 };
struct mzl_config {
 void *metadata_cpu;
 uint64_t metadata_physical;
 uint32_t metadata_capacity;
 uint64_t reservation_base;
 uint32_t reservation_bytes;
};
struct mzl_io {
 void *cookie;
 /* exactly 1 only with current epoch/owner, CP initialization+idle, held
  * OOB/power, reservation/no-overlap and owned metadata proved by the owner.
  * AUTH and later guards MUST NOT read or remap the reserved image range. */
 int (*guard)(void *,unsigned phase);
 int (*publish_metadata)(void *,void *cpu,uint64_t physical,unsigned bytes);
 /* Exact fixed destination and immutable source. The owner must publish the
  * stores and irreversibly end THIS adapter's CPU access before returning.
  * This is a software authority boundary, not a claim of hardware revoke. */
 int (*copy_segment)(void *,uint64_t,const uint8_t *,unsigned);
 int (*call)(void *,struct ggs_regs *);
 int (*delay_ms)(void *,unsigned);
};
struct mzl_result {
 unsigned started,phase,code,retained,metadata_copied,metadata_published;
 unsigned init_attempted,init_succeeded,mem_setup_attempted,mem_setup_succeeded;
 unsigned segment_copy_attempted,segment_published,auth_attempted,authenticated;
 unsigned actual_calls,guard_failed;
 int publish_code,copy_code;
 struct hpp_observation call[3];
 struct ggs_state transport;
};
struct mzl_context {
 const struct mzl_io *io;
 struct mzl_result *result;
 struct ggs_regs response;
 unsigned response_present;
 int response_transport;
};
static inline uint32_t mzl_crc32(const uint8_t *p,unsigned bytes) {
 uint32_t c=UINT32_MAX;
 for(unsigned i=0;i<bytes;i++) {
  c^=p[i];for(unsigned j=0;j<8;j++)c=(c>>1)^((0u-(c&1u))&0xedb88320u);
 }
 return ~c;
}
static inline int mzl_overlap(uint64_t a,uint64_t an,uint64_t b,uint64_t bn) {
 return a<=b?b-a<an:a-b<bn;
}
static inline int mzl_config_valid(const struct mzl_config *c) {
 if(!c || !c->metadata_cpu || ((uintptr_t)c->metadata_cpu&4095u) ||
  (uintptr_t)c->metadata_cpu>UINTPTR_MAX-4095u ||
  !c->metadata_physical || (c->metadata_physical&4095u) ||
  c->metadata_physical>UINT64_MAX-4095u || c->metadata_capacity!=MZL_METADATA_CAPACITY ||
  c->reservation_base!=MZL_RESERVATION_BASE || c->reservation_bytes!=MZL_RESERVATION_BYTES ||
  mzl_overlap(c->metadata_physical,MZL_METADATA_CAPACITY,MZL_RESERVATION_BASE,MZL_RESERVATION_BYTES) ||
  mzl_overlap((uintptr_t)c->metadata_cpu,MZL_METADATA_CAPACITY,
   (uintptr_t)meizuZapMetadata,sizeof meizuZapMetadata) ||
  mzl_overlap((uintptr_t)c->metadata_cpu,MZL_METADATA_CAPACITY,
   (uintptr_t)meizuZapSegment,sizeof meizuZapSegment))return 0;
 return 1;
}
static inline int mzl_capabilities(const struct ggs_state *q,const struct hpp_result *p) {
 if(!q || q->convention_verified!=1 || q->available!=1 || q->init_succeeded!=1 ||
  q->quarantined || !p || p->started!=1 || p->phase!=HPP_QUERY_COUNT+1 || p->code ||
  p->completed!=HPP_QUERY_COUNT || p->attempted_mask!=31 || p->valid_mask!=31 ||
  p->available_mask!=15 || p->supported_valid!=1 || p->supported!=1 ||
  p->actual_calls<HPP_QUERY_COUNT || p->guard_failed || p->transport.quarantined)return 0;
 for(unsigned i=0;i<HPP_QUERY_COUNT;i++) {
  struct ggs_regs expected;
  const struct hpp_observation *o=&p->query[i];
  if(hpp_frame(i,&expected) || !o->attempted || !o->valid || !o->actual_calls ||
   o->transport_code || !o->response_present || o->response_transport ||
   o->response.x[0] || !o->response.x[1])return 0;
  for(unsigned j=0;j<8;j++)if(o->request.x[j]!=expected.x[j])return 0;
 }
 return 1;
}
static inline int mzl_guard(struct mzl_context *c) {
 if(c->io->guard(c->io->cookie,c->result->phase)==1)return 0;
 c->result->guard_failed=1;return 1;
}
static inline int mzl_call(void *cookie,struct ggs_regs *frame) {
 struct mzl_context *c=(struct mzl_context*)cookie;
 if(mzl_guard(c))return 1;
 ++c->result->actual_calls;
 int code=c->io->call(c->io->cookie,frame);
 c->response=*frame;c->response_present=1;c->response_transport=code;
 int guard_code=mzl_guard(c);return code?code:guard_code;
}
static inline int mzl_delay(void *cookie,unsigned milliseconds) {
 struct mzl_context *c=(struct mzl_context*)cookie;
 if(milliseconds!=GGS_BUSY_DELAY_MS || mzl_guard(c))return 1;
 int code=c->io->delay_ms(c->io->cookie,milliseconds);
 int guard_code=mzl_guard(c);return code?code:guard_code;
}
static inline unsigned mzl_exchange(struct mzl_context *c,unsigned index,
 const struct ggs_regs *request) {
 struct mzl_result *r=c->result;struct hpp_observation *o=&r->call[index];
 const struct ggs_ops io={c,mzl_call,mzl_delay,0};
 o->request=*request;o->attempted=1;c->response_present=0;c->response_transport=0;
 unsigned before=r->actual_calls;
 int code=ggs_exchange_frame(&io,&r->transport,request);
 o->actual_calls=r->actual_calls-before;o->transport_code=(unsigned)code;
 o->last_input=r->transport.last_input;o->response_present=c->response_present;
 o->response_transport=c->response_transport;if(o->response_present)o->response=c->response;
 if(code)return r->guard_failed?MZL_GUARD:MZL_SCM;
 if(!o->response_present || o->response_transport)return MZL_SCM;
 // Unlike PAS_SUPPORTED, these three service returns require a1==0.
 if(o->response.x[1])return MZL_SECURE_RESULT;
 o->valid=1;return MZL_OK;
}
static inline unsigned mzl_run(const struct mzl_io *io,const struct mzl_config *config,
 const struct ggs_state *qualified,const struct hpp_result *capabilities,struct mzl_result *r) {
 if(!r)return MZL_ARGUMENT;
 if(r->started)return MZL_ALREADY_STARTED;
 if(!io || !io->guard || !io->publish_metadata || !io->copy_segment || !io->call ||
  !io->delay_ms || !mzl_config_valid(config))return r->code=MZL_ARGUMENT;
 if(!mzl_capabilities(qualified,capabilities))return r->code=MZL_QUALIFICATION;
 *r=(struct mzl_result){.started=0};r->started=1;r->phase=MZL_PHASE_QUALIFY;
 r->transport.convention_verified=1;
 struct mzl_context context={.io=io,.result=r};
 if(mzl_guard(&context))return r->code=MZL_GUARD;
 if(sizeof meizuZapMetadata!=MZL_METADATA_BYTES || sizeof meizuZapSegment!=MZL_SEGMENT_BYTES ||
  mzl_crc32(meizuZapMetadata,MZL_METADATA_BYTES)!=0x559f2432u ||
  mzl_crc32(meizuZapSegment,MZL_SEGMENT_BYTES)!=0xef6cc69bu)return r->code=MZL_ASSETS;
 r->phase=MZL_PHASE_METADATA;if(mzl_guard(&context))return r->code=MZL_GUARD;
 uint8_t *metadata=(uint8_t*)config->metadata_cpu;
 for(unsigned i=0;i<MZL_METADATA_BYTES;i++)metadata[i]=meizuZapMetadata[i];
 r->metadata_copied=1;if(mzl_guard(&context))return r->code=MZL_GUARD;
 r->phase=MZL_PHASE_PUBLISH;if(mzl_guard(&context))return r->code=MZL_GUARD;
 r->publish_code=io->publish_metadata(io->cookie,metadata,config->metadata_physical,MZL_METADATA_BYTES);
 if(mzl_guard(&context))return r->code=MZL_GUARD;
 if(r->publish_code)return r->code=MZL_PUBLISH;
 for(unsigned i=0;i<MZL_METADATA_BYTES;i++)if(metadata[i]!=meizuZapMetadata[i])return r->code=MZL_METADATA;
 r->metadata_published=1;
 r->phase=MZL_PHASE_INIT;
 if(mzl_guard(&context))return r->code=MZL_GUARD;
 // Even a transport/guard failure is not proof INIT_IMAGE had no effects.
 r->init_attempted=1;r->retained=1;
 const struct ggs_regs init={{0x42000201u,0x82,MZL_PAS_ID,config->metadata_physical,0,0,0,0}};
 unsigned code=mzl_exchange(&context,0,&init);if(code)return r->code=code;
 r->init_succeeded=1;r->phase=MZL_PHASE_MEM_SETUP;r->mem_setup_attempted=1;
 const struct ggs_regs setup={{0x42000202u,3,MZL_PAS_ID,MZL_RESERVATION_BASE,MZL_LOAD_SPAN,0,0,0}};
 code=mzl_exchange(&context,1,&setup);if(code)return r->code=code;
 r->mem_setup_succeeded=1;r->phase=MZL_PHASE_COPY;
 if(mzl_guard(&context))return r->code=MZL_GUARD;
 r->segment_copy_attempted=1;
 r->copy_code=io->copy_segment(io->cookie,MZL_RESERVATION_BASE,meizuZapSegment,MZL_SEGMENT_BYTES);
 if(mzl_guard(&context))return r->code=MZL_GUARD;
 if(r->copy_code)return r->code=MZL_COPY;
 r->segment_published=1;r->phase=MZL_PHASE_AUTH;r->auth_attempted=1;
 const struct ggs_regs auth={{0x42000205u,1,MZL_PAS_ID,0,0,0,0,0}};
 code=mzl_exchange(&context,2,&auth);if(code)return r->code=code;
 r->authenticated=1;r->phase=MZL_PHASE_DONE;
 // No reserved-memory read, reset, zero, unmap or free is performed here.
 return r->code=MZL_OK;
}
#endif
