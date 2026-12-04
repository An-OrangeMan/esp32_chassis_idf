#include "remote.h"
#define TEST __declspec(dllexport) int
#define CHECK(x) do { if (!(x)) return __LINE__; } while (0)
static command_t joy(int x) { return (command_t){ .kind='J', .first=x }; }

TEST test_remote_expiry(void) {
    remote_t r={0}; command_t out;
    CHECK(remote_claim(&r,123,1000));
    CHECK(remote_take(&r,1000,&out) && out.kind=='S');
    CHECK(remote_submit(&r,123,1,joy(5),2000)==REMOTE_OK);
    CHECK(remote_take(&r,2000,&out) && out.first==5);
    CHECK(remote_take(&r,602000,&out) && out.kind=='S');
    CHECK(remote_submit(&r,123,2,joy(5),602001)==REMOTE_UNAUTHORIZED);
    return 0;
}
TEST test_remote_stop_order(void) {
    remote_t r={0}; command_t out;
    remote_claim(&r,123,0); remote_take(&r,0,&out);
    CHECK(remote_submit(&r,123,1,joy(10),1)==REMOTE_OK);
    CHECK(remote_submit(&r,123,3,(command_t){.kind='S'},2)==REMOTE_OK);
    CHECK(remote_submit(&r,123,2,joy(20),3)==REMOTE_STALE);
    CHECK(remote_take(&r,4,&out) && out.kind=='S');
    CHECK(!remote_take(&r,5,&out));
    CHECK(remote_submit(&r,123,4,joy(-5),6)==REMOTE_OK);
    CHECK(remote_take(&r,7,&out) && out.first==-5);
    return 0;
}
TEST test_remote_latest(void) {
    remote_t r={0}; command_t out;
    remote_claim(&r,123,0);remote_take(&r,0,&out);
    for(unsigned i=1;i<=100;i++) CHECK(remote_submit(&r,123,i,joy((int)i),i)==REMOTE_OK);
    CHECK(remote_take(&r,101,&out) && out.first==100);
    CHECK(!remote_take(&r,102,&out));
    return 0;
}
TEST test_remote_owner(void) {
    remote_t r={0};
    CHECK(remote_claim(&r,123,0));CHECK(!remote_claim(&r,456,1));
    CHECK(remote_submit(&r,456,1,joy(5),2)==REMOTE_UNAUTHORIZED);
    CHECK(remote_claim(&r,456,600000));
    CHECK(remote_submit(&r,123,100,joy(5),600001)==REMOTE_UNAUTHORIZED);
    return 0;
}
TEST test_remote_estop(void) {
    remote_t r={0}; command_t out;
    remote_claim(&r,123,0);remote_submit(&r,123,1,joy(5),1);
    remote_stop(&r,true);
    CHECK(r.locked && !r.token);
    CHECK(remote_submit(&r,123,2,joy(5),2)==REMOTE_UNAUTHORIZED);
    CHECK(remote_take(&r,3,&out) && out.kind=='S');CHECK(!remote_take(&r,4,&out));
    CHECK(remote_claim(&r,456,5) && !r.locked);
    return 0;
}
TEST test_remote_release(void) {
    remote_t r={0}; command_t out;
    remote_claim(&r,123,0);remote_submit(&r,123,1,joy(5),1);
    CHECK(remote_submit(&r,123,3,(command_t){.kind='R'},2)==REMOTE_OK);
    CHECK(remote_submit(&r,123,2,joy(20),3)==REMOTE_UNAUTHORIZED);
    CHECK(remote_take(&r,4,&out) && out.kind=='S');CHECK(!remote_take(&r,5,&out));
    return 0;
}
TEST test_remote_invalid(void) {
    remote_t r={0};
    remote_claim(&r,123,0);
    CHECK(remote_submit(&r,123,1,joy(101),500000)==REMOTE_INVALID);
    CHECK(remote_submit(&r,123,1,(command_t){.kind='W'},500001)==REMOTE_INVALID);
    CHECK(r.sequence==0 && r.expires==600000);
    CHECK(remote_submit(&r,123,0,joy(5),500002)==REMOTE_STALE);
    return 0;
}
TEST test_remote_heartbeat(void) {
    remote_t r={0}; command_t out;
    remote_claim(&r,123,0);remote_take(&r,0,&out);
    CHECK(remote_submit(&r,123,1,(command_t){.kind='H'},500000)==REMOTE_OK);
    CHECK(!remote_take(&r,600000,&out));
    CHECK(remote_take(&r,1100000,&out) && out.kind=='S');
    CHECK(remote_submit(&r,123,2,(command_t){.kind='H'},1100001)==REMOTE_UNAUTHORIZED);
    return 0;
}
