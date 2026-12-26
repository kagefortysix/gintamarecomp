// SPDX-FileCopyrightText: Copyright 2026 gintamarecomp contributors
// SPDX-License-Identifier: GPL-2.0-or-later
/* Offline / single-player stubs for PS4 dialogs, recording, sharing, RemotePlay,
 * and PSN/Rudp/Json modules imported by Gintama Rumble (CUSA08278 & CUSA08279). */
#define _GNU_SOURCE
#include "runtime.h"
#include <stdio.h>
#include <string.h>

#define DIALOG_FINISHED 3
#define NP_SIGNED_OUT ((int32_t)0x80550006)

static ABI int32_t stub_ok(void) { return 0; }
static ABI int32_t stub_one(void) { return 1; }
static ABI int32_t stub_dialog_finished(void) { return DIALOG_FINISHED; }
static ABI int32_t stub_np_signed_out(void) { return NP_SIGNED_OUT; }

static ABI int32_t dialog_result_ok(void *result) {
    if (result) {
        memset(result, 0, 64);
        /* SceMsgDialogResult / SceSaveDataDialogResult:
         * mode=0, result=0 (OK), buttonId=1 (OK/YES) at offset +8. */
        int32_t *fields = (int32_t *)result;
        fields[0] = 0;
        fields[1] = 0;
        fields[2] = 1;
    }
    return 0;
}

static ABI int32_t dialog_result_zero(void *result) {
    if (result) memset(result, 0, 32);
    return 0;
}

static ABI int32_t np_poll_done(int32_t req_id, int32_t *result) {
    (void)req_id;
    if (result) *result = NP_SIGNED_OUT;
    return 1; /* completed */
}

extern void bbgpu_trophy_unlock_state(uint32_t *flags, uint32_t *count);

static ABI int32_t trophy_unlock_state(int32_t ctx, int32_t handle, void *flags, uint32_t *count) {
    (void)ctx;
    (void)handle;
    bbgpu_trophy_unlock_state((uint32_t *)flags, count);
    return 0;
}

static ABI int32_t netctl_get_result(int32_t event_type, int32_t *error_code) {
    (void)event_type;
    if (error_code) *error_code = 0;
    return 0;
}

static ABI int32_t video_rec_status(void *status) {
    if (status) memset(status, 0, 16);
    return 0;
}

typedef struct {
    const char *nid;
    void *fn;
} NidEntry;

static const NidEntry gintama_stubs[] = {
    /* libSceMsgDialog */
    {"Lr8ovHH9l6A", dialog_result_ok},     /* sceMsgDialogGetResult */
    {"HTrcDKlFKuM", stub_ok},              /* sceMsgDialogClose */
    {"wTpfglkmv34", stub_ok},              /* sceMsgDialogProgressBarSetValue */
    /* libSceSaveDataDialog */
    {"yEiJ-qqr6Cg", dialog_result_ok},     /* sceSaveDataDialogGetResult */
    {"fH46Lag88XY", stub_ok},              /* sceSaveDataDialogClose */
    {"en7gNVnh878", stub_one},             /* sceSaveDataDialogIsReadyToDisplay */
    {"hay1CfTmLyA", stub_ok},              /* sceSaveDataDialogProgressBarSetValue */
    /* libSceErrorDialog */
    {"I88KChlynSs", stub_ok},              /* sceErrorDialogInitialize */
    {"M2ZF-ClLhgY", stub_ok},              /* sceErrorDialogOpen */
    {"WWiGuh9XfgQ", stub_dialog_finished}, /* sceErrorDialogUpdateStatus */
    {"t2FvHRXzgqk", stub_dialog_finished}, /* sceErrorDialogGetStatus */
    {"9XAxK2PMwk8", stub_ok},              /* sceErrorDialogTerminate */
    {"ekXHb1kDBl0", stub_ok},              /* sceErrorDialogClose */
    /* libSceWebBrowserDialog */
    {"jqb7HntFQFc", stub_ok},              /* sceWebBrowserDialogInitialize */
    {"FraP7debcdg", stub_ok},              /* sceWebBrowserDialogOpen */
    {"h1dR-t5ISgg", stub_dialog_finished}, /* sceWebBrowserDialogUpdateStatus */
    {"vCaW0fgVQmc", dialog_result_zero},   /* sceWebBrowserDialogGetResult */
    {"ocHtyBwHfys", stub_ok},              /* sceWebBrowserDialogTerminate */
    {"PSK+Eik919Q", stub_ok},              /* sceWebBrowserDialogClose */
    /* libSceSigninDialog */
    {"Bw31liTFT3A", stub_dialog_finished}, /* sceSigninDialogUpdateStatus */
    {"LXlmS6PvJdU", stub_ok},              /* sceSigninDialogTerminate */
    /* libSceNetCtl & libSceNpTrophy */
    {"0cBgduPRR+M", netctl_get_result},    /* sceNetCtlGetResult */
    {"LHuSmO3SLd8", trophy_unlock_state},  /* sceNpTrophyGetTrophyUnlockState */
    /* libSceVideoRecording */
    {"KHvkPQJDMLk", stub_ok},              /* sceVideoRecordingClose */
    {"tWoe9IlGAhs", stub_ok},              /* sceVideoRecordingStart */
    {"OOFxrMY+mfI", stub_ok},              /* sceVideoRecordingStop */
    {"Fc8qxlKINYQ", stub_ok},              /* sceVideoRecordingSetInfo */
    {"fZJQzFK4Gv4", video_rec_status},     /* sceVideoRecordingGetStatus */
    {"s28dalBwp2g", stub_ok},
    {"bGYkY6q3bIw", stub_ok},
    /* libSceScreenShot */
    {"2xxUtuC-RzE", stub_ok},              /* sceScreenShotEnable */
    {"tIYf0W5VTi8", stub_ok},              /* sceScreenShotDisable */
    {"ahHhOf+QNkQ", stub_ok},              /* sceScreenShotSetOverlayImage */
    {"G7KlmIYFIZc", stub_ok},              /* sceScreenShotSetParam */
    /* libSceSharePlay */
    {"isruqthpYcw", stub_ok},              /* sceSharePlayInitialize */
    {"UaLjloJinow", stub_ok},              /* sceSharePlayTerminate */
    {"co2NCj--pnc", stub_ok},              /* sceSharePlaySetProhibition */
    {"+MCXJlWdi+s", stub_ok},
    /* libSceGameLiveStreaming */
    {"kvYEw2lBndk", stub_ok},              /* sceGameLiveStreamingInitialize */
    {"9yK6Fk8mKOQ", stub_ok},              /* sceGameLiveStreamingTerminate */
    {"dWM80AX39o4", stub_ok},
    {"lK8dLBNp9OE", stub_ok},
    /* libSceRemoteplay */
    {"k1SwgkMSOM8", stub_ok},              /* sceRemoteplayInitialize */
    {"mrNh78tBpmg", stub_ok},              /* sceRemoteplayProhibit */
    {"BOwybKVa3Do", stub_ok},
    /* libSceNpCommerce */
    {"DHmwsa6S8Tc", stub_ok},              /* sceNpCommerceShowPsStoreIcon */
    {"dsqCVsNM0Zg", stub_ok},              /* sceNpCommerceHidePsStoreIcon */
    {"r42bWcQbtZY", dialog_result_zero},   /* sceNpCommerceDialogGetResult */
    {"uKTDW8hk-ts", stub_ok},              /* sceNpCommerceSetPsStoreIconLayout */
    /* libSceNpScore */
    {"GWnWQNXZH5M", stub_ok},
    {"m1DfNRstkSQ", np_poll_done},         /* sceNpScorePollAsync */
    {"Q0Avi9kebsY", stub_np_signed_out},   /* sceNpScoreGetBoardInfoAsync */
    {"ANJssPz3mY0", stub_np_signed_out},   /* sceNpScoreRecordScoreAsync */
    {"6-G9OxL5DKg", stub_ok},
    {"PP9jx8s0574", stub_np_signed_out},
    {"y5ja7WI05rs", stub_np_signed_out},
    {"1gL5PwYzrrw", stub_np_signed_out},
    /* libSceNpAuth */
    {"qAUXQ9GdWp8", stub_np_signed_out},   /* sceNpAuthGetAuthorizationCodeA */
    {"CocbHVIKPE8", stub_np_signed_out},   /* sceNpAuthGetIdTokenA */
    /* libSceNpManager */
    {"rbknaUjpqWo", stub_ok},
    {"m9L3O6yst-U", stub_ok},
    {"KswxLxk4c1Y", stub_ok},
    {"qQJfO8HAiaY", stub_np_signed_out},
    {"aJZyCcHxzu4", stub_np_signed_out},
    {"M3wFXbYQtAA", stub_np_signed_out},
    {"8Z2Jc5GvGDI", stub_np_signed_out},
    {"jyi5p9XWUSs", stub_np_signed_out},
    /* libSceNpMatching2 */
    {"ajvzc8e2upo", stub_ok},
    {"V6KSpKv9XJE", stub_ok},
    {"26vWrPAWJfM", stub_np_signed_out},
    {"dMQ+xGvTdqM", stub_np_signed_out},
    {"KC+GnHzrK2o", stub_np_signed_out},
    {"GyI2f9yDUXM", stub_np_signed_out},
    {"gQ6cUriNpgs", stub_np_signed_out},
    {"uBESzz4CQws", stub_np_signed_out},
    {"opDpl74pi2E", stub_np_signed_out},
    {"Iw2h0Jrrb5U", stub_np_signed_out},
    /* libSceNpTus */
    {"2eq1bMwgZYo", stub_ok},
    {"t7b6dmpQNiI", stub_ok},
    {"4u58d6g6uwU", stub_ok},
    {"1n-dGukBgnY", stub_np_signed_out},
    {"3bh2aBvvmvM", stub_np_signed_out},
    {"H3uq7x0sZOI", stub_np_signed_out},
    {"CcIH40dYS88", stub_np_signed_out},
    {"xzG8mG9YlKY", stub_np_signed_out},
    /* libSceNpWebApi & libSceHttp */
    {"gVNNyxf-1Sg", stub_np_signed_out},
    {"zk6c65xoyO0", stub_np_signed_out},
    {"KjNeZ-29ysQ", stub_np_signed_out},
    {"qWcbJkBj1Lg", stub_np_signed_out},
    {"Kiwv9r4IZCc", stub_ok},
    /* libSceRudp (offline) */
    {"l4SLBpKUDK4", stub_ok}, {"CAbbX6BuQZ0", stub_ok}, {"6PBNpsgyaxw", stub_ok},
    {"3hBvwqEwqj8", stub_ok}, {"wIJsiqY+BMk", stub_ok}, {"Px0miD2LuW0", stub_ok},
    {"mCQIhSmCP6o", stub_ok}, {"sAZqO2+5Qqo", stub_ok}, {"fRc1ahQppR4", stub_ok},
    {"i3STzxuwPx0", stub_ok}, {"amuBfI-AQc4", stub_ok}, {"szEVu+edXV4", stub_ok},
    {"+BJ9svDmjYs", stub_ok}, {"haMpc7TFx0A", stub_ok}, {"MVbmLASjn5M", stub_ok},
    {"M6ggviwXpLs", stub_ok}, {"rZqWV3eXgOA", stub_ok}, {"SUEVes8gvmw", stub_ok},
    {"beAsSTVWVPQ", stub_ok}, {"0yzYdZf0IwE", stub_ok}, {"OMYRTU0uc4w", stub_ok},
    {"KaPL3fbTLCA", stub_ok},
    /* libSceJson (offline) */
    {"Cxwy7wHq4J0", stub_ok}, {"PR5k1penBLM", stub_ok}, {"6qFqND4iwPA", stub_ok},
    {"-hJRce8wn1U", stub_ok}, {"OcAgPxcq5Vk", stub_ok}, {"Xbl-LYVFNEE", stub_ok},
    {"FIjXN2TkuTs", stub_ok}, {"qBMjqyBn3OM", stub_ok}, {"WTtYf+cNnXI", stub_ok},
    {"S5JxQnoGF3E", stub_ok}, {"zTwZdI8AZ5Y", stub_ok}, {"DIxvoy7Ngvk", stub_ok},
    {"RBw+4NukeGQ", stub_ok}, {"epJ6x2LV0kU", stub_ok}, {"HwDt5lD9Bfo", stub_ok},
    {"XlWbvieLj2M", stub_ok}, {"L1KAkYWml-M", stub_ok}, {"VbFjEs--uiA", stub_ok},
};

uintptr_t runtime_gintama_stubs_resolve(const char *name) {
    for (size_t i = 0; i < sizeof(gintama_stubs) / sizeof(*gintama_stubs); ++i) {
        if (runtime_nid_is(name, gintama_stubs[i].nid)) return (uintptr_t)gintama_stubs[i].fn;
    }
    return 0;
}
