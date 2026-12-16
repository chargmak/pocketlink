#include "global.h"
#include "librfu.h"

// Results for the test harness, at a fixed address.
struct Status {
    u32 magic, stage, checkId, lastErr, role, slot, partnerId, frames;
    u32 sent, mscCount, recvCount, lastRecv[4], recvCountFrom[4], linkLoss, lossReason, connCount, lastCmd;
};
#define ST ((volatile struct Status *)0x02000000)

static u32 sApiBuf[RFU_API_BUFF_SIZE_ROM / 4 + 16];
static IntrFunc sSioIntr, sTimerIntr;
static volatile u32 sVblank;
static volatile u8 sParentFinished;
static u32 sSend[3];
static u32 sRecv[4][3];
static u8 sSlot;

void irq_dispatch(u16 flags) {
    if (flags & INTR_FLAG_SERIAL) { if (sSioIntr) sSioIntr(); }
    if (flags & INTR_FLAG_TIMER3) { if (sTimerIntr) sTimerIntr(); }
    if (flags & INTR_FLAG_VBLANK) sVblank++;
}

static void waitFrame(void) {
    u32 v = sVblank;
    while (sVblank == v) ;
    ST->frames++;
}

static u16 req(void) {
    u16 r = rfu_waitREQComplete();
    if (r) ST->lastErr = r;
    return r;
}

static void reqCb(u16 cmd, u16 result) { ST->lastCmd = cmd | ((u32)result << 16); }

static u8 role(void) { return *(volatile u8 *)0x080000BE; }  // 0 = parent, 1.. = child
static u8 children(void) { return *(volatile u8 *)0x080000BF; }

static void recordRecv(int slot) {
    if (gRfuSlotStatusUNI[slot]->recv.newDataFlag) {
        ST->lastRecv[slot] = sRecv[slot][1];
        ST->recvCountFrom[slot]++;
        ST->recvCount++;
        rfu_UNI_clearRecvNewDataFlag(slot);
    }
}

static void mscParent(u16 cmd) { sParentFinished = 1; ST->mscCount++; }

static void mscChild(u16 cmd) {
    ST->mscCount++;
    rfu_REQ_recvData();
    rfu_waitREQComplete();
    recordRecv(sSlot);
    sSend[0] = 0xC0DE0000 | role();
    sSend[1]++;
    ST->sent = sSend[1];
    rfu_UNI_readySendData(sSlot);
    rfu_REQ_sendData(TRUE);
}

static void watch(void) {
    u8 loss, reason, rec;
    if (rfu_getMasterSlave() == AGB_CLK_MASTER) {
        rfu_REQBN_watchLink(0, &loss, &reason, &rec);
        if (loss) { ST->linkLoss |= loss; ST->lossReason = reason; }
    }
}

int main(void) {
    ST->magic = 0x52465554;  // "RFUT"
    ST->role = role();
    REG_IME = 0;
    REG_DISPSTAT = DISPSTAT_VBLANK_INTR;
    REG_IE = INTR_FLAG_VBLANK;
    REG_IME = 1;

    rfu_initializeAPI(sApiBuf, sizeof(sApiBuf), &sSioIntr, FALSE);
    rfu_setTimerInterrupt(3, &sTimerIntr);
    rfu_setREQCallback(reqCb);
    REG_IE |= INTR_FLAG_SERIAL | INTR_FLAG_TIMER3;
    ST->stage = 1;
    ST->checkId = rfu_REQBN_softReset_and_checkID();
    if (ST->checkId != RFU_ID) { ST->stage = 0xE1; for (;;) waitFrame(); }
    ST->stage = 2;
    rfu_REQ_reset(); req();
    rfu_REQ_configSystem(role() == 0 ? 0 : 0, 4, 32); req();
    static const u8 gname[16] = "PLTEST";
    static const u8 uname[8] = "PLAYER";
    rfu_REQ_configGameData(0, 0x1234, gname, uname); req();
    ST->stage = 3;

    if (role() == 0) {
        rfu_REQ_startSearchChild(); req();
        while (gRfuLinkStatus->connCount < children()) {
            waitFrame();
            rfu_REQ_pollSearchChild(); req();
            ST->connCount = gRfuLinkStatus->connCount;
        }
        rfu_REQ_endSearchChild(); req();
        ST->stage = 4;
        rfu_setMSCCallback(mscParent);
        for (int i = 0; i < RFU_CHILD_MAX; i++)
            if (gRfuLinkStatus->connSlotFlag & (1 << i)) rfu_setRecvBuffer(TYPE_UNI, i, sRecv[i], sizeof(sRecv[i]));
        u16 e = rfu_UNI_setSendData(gRfuLinkStatus->connSlotFlag, sSend, sizeof(sSend));
        if (e) { ST->lastErr = e; ST->stage = 0xE4; }
        ST->stage = 5;
        for (;;) {
            waitFrame();
            rfu_REQ_recvData(); req();
            for (int i = 0; i < RFU_CHILD_MAX; i++) recordRecv(i);
            watch();
            sSend[0] = 0xC0DE0000;
            sSend[1]++;
            ST->sent = sSend[1];
            sParentFinished = 0;
            rfu_UNI_readySendData(0);
            rfu_REQ_sendData(TRUE);
        }
    } else {
        for (;;) {
            rfu_REQ_startSearchParent(); req();
            for (int f = 0; f < 20; f++) { waitFrame(); rfu_REQ_pollSearchParent(); req(); }
            rfu_REQ_endSearchParent(); req();
            if (gRfuLinkStatus->findParentCount) break;
        }
        ST->stage = 4;
        ST->partnerId = gRfuLinkStatus->partner[0].id;
        rfu_REQ_startConnectParent(gRfuLinkStatus->partner[0].id); req();
        u8 status = 0xFF, slot = 0;
        for (int f = 0; f < 120; f++) {
            waitFrame();
            rfu_REQ_pollConnectParent(); req();
            if (rfu_getConnectParentStatus(&status, &slot) == 0 && status == 0) break;
        }
        rfu_REQ_endConnectParent(); req();
        if (status != 0) { ST->stage = 0xE5; for (;;) waitFrame(); }
        sSlot = slot;
        ST->slot = slot;
        ST->stage = 5;
        rfu_setMSCCallback(mscChild);
        rfu_setRecvBuffer(TYPE_UNI, slot, sRecv[slot], sizeof(sRecv[slot]));
        u16 e = rfu_UNI_setSendData(1 << slot, sSend, sizeof(sSend));
        if (e) { ST->lastErr = e; ST->stage = 0xE6; }
        sSend[0] = 0xC0DE0000 | role();
        rfu_UNI_readySendData(slot);
        rfu_REQ_sendData(TRUE);
        ST->stage = 6;
        for (;;) { waitFrame(); watch(); }
    }
}
