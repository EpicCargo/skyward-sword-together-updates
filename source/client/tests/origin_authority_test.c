// Recovery-mode authority checks without the engine: every identity field of a
// lease must match the ACTIVE cohort, and a teardown withdraws it at once.
// (origin_recovery_test covers the native command policy and needs the engine.)
#include "../src/sst_origin.h"
#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
static SstOriginCohort cohort(void) {
 SstOriginCohort c={.actor_address=0x100000,.actor_instance=42,.resource_file=0x400000,.family=1,.named_mask=15,.corroborated_mask=15,.callback_mask=15,.complex_mask=15};
 const unsigned m[4]={0x540,0x5f8,0x648,0x7e0},cb[4]={0xa90,0xaa8,0x1f38,0x820};
 for(unsigned i=0;i<4;i++){c.models[i]=c.actor_address+m[i];c.callbacks[i]=c.actor_address+cb[i];c.objects[i]=0x300000+i*0x1000;c.resources[i]=0x400100+i*0x1000;}
 return c;
}
static const SstScene scene={.stage="F009r",.room=0,.layer=1,.entrance=0};
static uint64_t construct(SstOriginCohort c) {
 SstOriginModelAttempt a;sst_origin_model_begin(0,c.actor_address,&a);uint64_t e=a.epoch;
 assert(sst_origin_observation_enter());assert(sst_origin_model_bind(&a,c.actor_instance));assert(sst_origin_model_complete(&a,&c));
 sst_origin_observation_leave();sst_origin_model_end(&a);return e;
}
static bool activate(SstOriginCohort c) {
 SstOriginCohort candidate;assert(sst_origin_activation_enter(&candidate));
 bool ok=sst_origin_activation_commit(&c,&scene,true,true,1);sst_origin_activation_leave();return ok;
}
static SstOriginIdentity identity(SstOriginCohort c,unsigned role,uint64_t epoch) {
 return (SstOriginIdentity){.actor_address=c.actor_address,.actor_instance=c.actor_instance,.scene=scene,.model_address=c.models[role],
  .object_address=c.objects[role],.resource_address=c.resources[role],.role=(uint16_t)role,.model_registration_generation=1,.model_allocation_epoch=epoch};
}
static bool owner_elsewhere;
static void *other_thread(void *p){(void)p;owner_elsewhere=sst_origin_recovery_owner_current();return NULL;}
int main(void) {
 assert(!sst_origin_feature_enabled()); // the test environment never opts in
 assert(sst_origin_recovery_owner_current()); // no recovery mode yet: anyone is current
 assert(sst_origin_recovery_enable() && sst_origin_recovery_enable());
 SstOriginCohort c=cohort();SstOriginIdentity id=identity(c,0,0);
 assert(!sst_origin_candidate_exists() && !sst_origin_member_generation(&id) && !sst_origin_active_scene_matches(&scene));
 uint64_t epoch=construct(c);assert(epoch && sst_origin_candidate_exists());
 assert(!sst_origin_member_generation(&id) && !sst_origin_active_scene_matches(&scene)); // candidate is not authority
 SstOriginProof proof={.identity=identity(c,0,epoch),.recorded_ms=100};SstOriginMarker mark,out_mark;
 assert(!sst_origin_publish(&proof,100,&mark) && sst_origin_is_forced(mark)); // not ACTIVE yet
 assert(activate(c) && sst_origin_active_generation()==epoch);
 // The thread that constructed owns recovery; another thread is not current.
 assert(sst_origin_recovery_owner_current());pthread_t t;assert(!pthread_create(&t,NULL,other_thread,NULL));
 assert(!pthread_join(t,NULL));assert(!owner_elsewhere);sst_origin_recovery_owner_check();
 // Scene authority: exact stage/room/layer/entrance, bounded stage only.
 assert(sst_origin_active_scene_matches(&scene) && !sst_origin_active_scene_matches(NULL));
 SstScene s=scene;s.entrance++;assert(!sst_origin_active_scene_matches(&s));
 s=scene;s.layer=0;assert(!sst_origin_active_scene_matches(&s));
 s=scene;s.room=1;assert(!sst_origin_active_scene_matches(&s));
 s=scene;strcpy(s.stage,"F009");assert(!sst_origin_active_scene_matches(&s));
 memset(s.stage,'F',sizeof s.stage);assert(!sst_origin_active_scene_matches(&s));
 // Every role of the ACTIVE cohort is a member; any single field changed is not.
 for(unsigned role=0;role<4;role++){id=identity(c,role,0);assert(sst_origin_member_generation(&id)==epoch);}
 assert(!sst_origin_member_generation(NULL));
 for(unsigned field=0;field<11;field++) {
  SstOriginIdentity bad=identity(c,1,epoch);
  switch(field) {
  case 0:bad.role=4;break;
  case 1:bad.actor_address++;break;
  case 2:bad.actor_instance++;break;
  case 3:bad.model_address=c.models[2];break;   // another role's model
  case 4:bad.object_address=c.objects[0];break;
  case 5:bad.resource_address=c.resources[3];break;
  case 6:strcpy(bad.scene.stage,"F000");break;
  case 7:bad.scene.room=2;break;
  case 8:bad.scene.layer=2;break;
  case 9:bad.scene.entrance=3;break;
  default:bad.model_allocation_epoch=epoch+1;break; // only checked on publish (member ignores it)
  }
  if(field<10)assert(!sst_origin_member_generation(&bad));
  SstOriginProof p={.identity=bad,.recorded_ms=100};
  assert(!sst_origin_publish(&p,100,&out_mark) && sst_origin_is_forced(out_mark));
 }
 assert(!sst_origin_hard_failed()); // refused proofs are not a hard failure
 // A matching proof is published and authorized while fresh, for its own marker only.
 assert(sst_origin_publish(&proof,100,&mark));SstOriginProof got;
 assert(sst_origin_authorize(mark,100,&got) && got.identity.model_allocation_epoch==epoch && got.identity.actor_instance==42);
 assert(!sst_origin_authorize(mark,100,NULL));
 assert(!sst_origin_authorize(sst_origin_forced_unresolved(),100,&got) && !got.recorded_ms);
 assert(!sst_origin_authorize(sst_origin_none(),100,&got));
 assert(sst_origin_authorize(mark,100+SST_ORIGIN_MAX_AGE_MS,&got));
 assert(!sst_origin_authorize(mark,99,&got)); // clock before the record: expired, lease dropped
 assert(!sst_origin_authorize(mark,100,&got));
 // Emission is admitted while ACTIVE and pairs with its own leave.
 assert(sst_origin_emission_enter());assert(sst_origin_publish(&proof,150,&mark));sst_origin_emission_leave();
 assert(sst_origin_authorize(mark,150,&got));
 // Teardown of the actor withdraws authority, membership and scene at once.
 SstOriginModelAttempt d;sst_origin_model_begin(2,c.actor_address,&d);sst_origin_model_end(&d);
 assert(!sst_origin_active_generation() && !sst_origin_authorize(mark,150,&got));
 id=identity(c,0,0);assert(!sst_origin_member_generation(&id) && !sst_origin_active_scene_matches(&scene));
 assert(!sst_origin_publish(&proof,150,&mark));
 // A new cohort at the same addresses needs a new epoch: the old proof stays refused.
 uint64_t next=construct(c);assert(next>epoch && activate(c));
 assert(!sst_origin_publish(&proof,150,&mark));proof.identity.model_allocation_epoch=next;
 assert(sst_origin_publish(&proof,150,&mark) && sst_origin_authorize(mark,150,&got));
 assert(!sst_origin_hard_failed());
 puts("origin authority PASS: ACTIVE-only leases, per-field identity/scene match, fresh markers only, owner thread, teardown withdraws");
 return 0;
}
